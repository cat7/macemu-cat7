/*
 *  prefs_editor_imgui.cpp - Preferences editor, Dear ImGui on SDL3 (prototype)
 *
 *  One editor for Windows, macOS and Linux: it uses only SDL3 (which the
 *  emulators already use) and Dear ImGui, compiled in. It reads and writes
 *  the prefs through the normal prefs.cpp/prefs_items.cpp code.
 *
 *  Every prefs item has a place in one of the panes, in groups with a small
 *  header. A control is only shown if this platform's build knows the item
 *  (common_prefs_items/platform_prefs_items), so e.g. the Windows-only
 *  Ethernet settings don't appear on macOS.
 *
 *  Basilisk II (C) Christian Bauer et al.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include <string>
#include <vector>
#include <mutex>
#include <initializer_list>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <dirent.h>
#include <spawn.h>
#include <unistd.h>
extern char **environ;
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <vmnet/vmnet.h>
#include <SystemConfiguration/SystemConfiguration.h>
#endif

#include <SDL3/SDL.h>
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

#include "prefs.h"
#include "drive_list.h"
#if defined(SHEEPSHAVER) && defined(__APPLE__)
#include "usb_list.h"
#endif
#ifdef _WIN32
#include <tchar.h>
#include <winspool.h>
#include "util_windows.h"
#endif
#ifdef HAVE_CUPS
#include <cups/cups.h>
#endif

#ifdef SHEEPSHAVER
#define PROGRAM_NAME "SheepShaver"
#define EMULATOR_FILE "SheepShaver"		// SheepShaver.exe, SheepShaver.app
#else
#define PROGRAM_NAME "Basilisk II"
#define EMULATOR_FILE "BasiliskII"
#endif

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#define HAVE_JIT_PANE 1		// the 68k JIT compiler only exists for x86
#endif

const int CDROM_REF_NUM = -62;		// RefNum of the CD-ROM driver ("bootdriver")

static SDL_Window *window;
static std::string program_dir(void);

// Layout unit: widths, the label column and the control heights come from
// this, not from the font, so the editor has the same size on every system
// (the fonts' letters differ in size at the same nominal size, see load_font())
static const float UI_EM = 17.0f;
static float ui_scale = 1;

static float ui_em(void)
{
	return UI_EM * ui_scale;
}


/*
 *  Prefs items of this platform
 */

static bool known(const char *name)
{
	for (const prefs_desc *d = common_prefs_items; d->name; d++)
		if (strcmp(d->name, name) == 0)
			return true;
	for (const prefs_desc *d = platform_prefs_items; d->name; d++)
		if (strcmp(d->name, name) == 0)
			return true;
	return false;
}

static std::string pref_string(const char *name)
{
	const char *s = PrefsFindString(name);
	return s ? s : "";
}


/*
 *  File dialogs: SDL calls back (on Windows from another thread), so the
 *  result is queued and handled in the main loop
 */

enum DialogKind {
	DLG_ADD_VOLUME,		// add disk/CD images to the volume list
	DLG_CREATE_VOLUME,	// new empty disk image
	DLG_ADD_FLOPPY,		// add floppy images
	DLG_PREF_FILE,		// set a string prefs item to a file
	DLG_PREF_FOLDER		// set a string prefs item to a folder
};

struct DialogRequest {
	DialogKind kind;
	std::string pref;
};

struct DialogResult {
	DialogKind kind;
	std::string pref;
	std::string path;
};

static std::mutex dialog_mutex;
static std::vector<DialogResult> dialog_results;

static void SDLCALL dialog_done(void *userdata, const char * const *files, int)
{
	DialogRequest *req = (DialogRequest *)userdata;
	if (files != NULL) {
		std::lock_guard<std::mutex> lock(dialog_mutex);
		for (int i = 0; files[i]; i++)
			dialog_results.push_back({req->kind, req->pref, files[i]});
	}
	delete req;
}

static void open_dialog(DialogKind kind, const char *pref = "")
{
	DialogRequest *req = new DialogRequest{kind, pref};
	switch (kind) {
		case DLG_ADD_VOLUME:
		case DLG_ADD_FLOPPY:
			SDL_ShowOpenFileDialog(dialog_done, req, window, NULL, 0, NULL, true);
			break;
		case DLG_CREATE_VOLUME:
			SDL_ShowSaveFileDialog(dialog_done, req, window, NULL, 0, NULL);
			break;
		case DLG_PREF_FILE:
			SDL_ShowOpenFileDialog(dialog_done, req, window, NULL, 0, NULL, false);
			break;
		case DLG_PREF_FOLDER:
			SDL_ShowOpenFolderDialog(dialog_done, req, window, NULL, false);
			break;
	}
}


/*
 *  Controls
 */

// Small header over a group of settings; not shown if this platform has
// none of the group's prefs items
static void section(const char *title, std::initializer_list<const char *> items = {})
{
	if (items.size()) {
		bool any = false;
		for (auto i : items)
			any |= known(i);
		if (!any)
			return;
	}
	ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.5f));
	ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
	ImGui::SeparatorText(title);
	ImGui::PopStyleColor();
}

// Label on the left, the control after it in a common column
static float label_column(void)
{
	return ui_em() * 11;
}

static void label(const char *text)
{
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted(text);
	ImGui::SameLine(label_column());
}

// Center the next control of the given width in the table cell
static void center_in_cell(float width)
{
	float off = (ImGui::GetContentRegionAvail().x - width) * 0.5f;
	if (off > 0)
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + off);
}

// Tick boxes: a bit smaller than the other controls (less padding around
// the box; the label keeps the normal text size)
static float checkbox_size(void)
{
	return ImGui::GetFrameHeight() * 0.8f;
}

static float checkbox_pad(void)
{
	return (checkbox_size() - ImGui::GetFontSize()) * 0.5f;
}

static bool checkbox(const char *label, bool *v)
{
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, checkbox_pad()));
	bool changed = ImGui::Checkbox(label, v);
	ImGui::PopStyleVar();
	return changed;
}

// Tick box without label, centered in the table cell
static bool cell_checkbox(const char *id, bool *v)
{
	center_in_cell(checkbox_size());
	ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (ImGui::GetFrameHeight() - checkbox_size()) * 0.5f);
	return checkbox(id, v);
}

// A row of buttons spread over the full width; returns the index clicked, or -1.
// disabled: index of a button to show disabled, or -1
static int button_row(const char * const *labels, int n, int disabled = -1)
{
	float spacing = ImGui::GetStyle().ItemSpacing.x;
	float w = (ImGui::GetContentRegionAvail().x - spacing * (n - 1)) / n;
	int clicked = -1;
	for (int i = 0; i < n; i++) {
		if (i)
			ImGui::SameLine();
		ImGui::BeginDisabled(i == disabled);
		if (ImGui::Button(labels[i], ImVec2(w, 0)))
			clicked = i;
		ImGui::EndDisabled();
	}
	return clicked;
}

// A path that doesn't fit: cut at the front, so the file name stays visible
static void path_text(const std::string &path, float width)
{
	if (ImGui::CalcTextSize(path.c_str()).x <= width) {
		ImGui::TextUnformatted(path.c_str());
		return;
	}
	size_t start = 0;
	while (start < path.size() && ImGui::CalcTextSize(("..." + path.substr(start)).c_str()).x > width)
		start++;
	ImGui::TextUnformatted(("..." + path.substr(start)).c_str());
}

// Tick box bound to a boolean prefs item; inverted: ticked = item false
static void pref_checkbox(const char *text, const char *name, bool inverted = false)
{
	if (!known(name))
		return;
	bool b = PrefsFindBool(name) != inverted;
	if (checkbox(text, &b))
		PrefsReplaceBool(name, b != inverted);
}

// Text field bound to a string prefs item
static void pref_text(const char *text, const char *name, float width = 0)
{
	if (!known(name))
		return;
	label(text);
	char buf[1024];
	SDL_strlcpy(buf, pref_string(name).c_str(), sizeof(buf));
	ImGui::SetNextItemWidth(width > 0 ? width : -FLT_MIN);
	if (ImGui::InputText((std::string("##") + name).c_str(), buf, sizeof(buf)))
		PrefsReplaceString(name, buf);
}

// Text field bound to a string prefs item holding a path, with "Browse...";
// empty_hint: shown in the empty field, and a "Clear" button empties it
static void pref_path(const char *text, const char *name, bool folder = false, const char *empty_hint = NULL)
{
	if (!known(name))
		return;
	label(text);
	char buf[1024];
	SDL_strlcpy(buf, pref_string(name).c_str(), sizeof(buf));
	ImGui::PushID(name);
	const ImGuiStyle &st = ImGui::GetStyle();
	float buttons_w = ImGui::CalcTextSize("Browse...").x + st.ItemSpacing.x + st.FramePadding.x * 2;
	if (empty_hint)
		buttons_w += ImGui::CalcTextSize("Clear").x + st.ItemSpacing.x + st.FramePadding.x * 2;
	ImGui::SetNextItemWidth(-buttons_w);
	if (ImGui::InputTextWithHint("##path", empty_hint ? empty_hint : "", buf, sizeof(buf)))
		PrefsReplaceString(name, buf);
	ImGui::SameLine();
	if (ImGui::Button("Browse..."))
		open_dialog(folder ? DLG_PREF_FOLDER : DLG_PREF_FILE, name);
	if (empty_hint) {
		ImGui::SameLine();
		ImGui::BeginDisabled(buf[0] == 0);
		if (ImGui::Button("Clear"))
			PrefsReplaceString(name, "");
		ImGui::EndDisabled();
	}
	ImGui::PopID();
}

// Number field bound to an integer prefs item
static void pref_int(const char *text, const char *name, int min, int max, const char *unit = NULL)
{
	if (!known(name))
		return;
	label(text);
	int v = PrefsFindInt32(name);
	ImGui::SetNextItemWidth(ui_em() * 8);
	if (ImGui::InputInt((std::string("##") + name).c_str(), &v)) {
		v = v < min ? min : v > max ? max : v;
		PrefsReplaceInt32(name, v);
	}
	if (unit) {
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(unit);
	}
}

struct IntChoice {
	int value;
	const char *text;
};

// Drop-down for an integer prefs item; a value not in the list shows as "Other"
static void pref_int_combo(const char *text, const char *name, const IntChoice *choices, int n, float width = 0)
{
	if (!known(name))
		return;
	label(text);
	int v = PrefsFindInt32(name);
	std::string cur = "Other (" + std::to_string(v) + ")";
	for (int i = 0; i < n; i++)
		if (choices[i].value == v)
			cur = choices[i].text;
	ImGui::SetNextItemWidth(width > 0 ? width : ui_em() * 16);
	if (ImGui::BeginCombo((std::string("##") + name).c_str(), cur.c_str())) {
		for (int i = 0; i < n; i++)
			if (ImGui::Selectable(choices[i].text, choices[i].value == v))
				PrefsReplaceInt32(name, choices[i].value);
		ImGui::EndCombo();
	}
}

struct StringChoice {
	const char *value;
	const char *text;
};

// Drop-down for a string prefs item; a value not in the list is shown as is.
// "" as a choice value removes the item.
static void pref_string_combo(const char *text, const char *name, const StringChoice *choices, int n, float width = 0)
{
	if (!known(name))
		return;
	label(text);
	std::string v = pref_string(name);
	std::string cur = v;
	for (int i = 0; i < n; i++)
		if (v == choices[i].value)
			cur = choices[i].text;
	ImGui::SetNextItemWidth(width > 0 ? width : ui_em() * 16);
	if (ImGui::BeginCombo((std::string("##") + name).c_str(), cur.c_str())) {
		for (int i = 0; i < n; i++)
			if (ImGui::Selectable(choices[i].text, v == choices[i].value)) {
				if (choices[i].value[0])
					PrefsReplaceString(name, choices[i].value);
				else
					PrefsRemoveItem(name);
			}
		ImGui::EndCombo();
	}
}

// Text field with a list of suggestions, for a string prefs item
static void pref_text_with_list(const char *text, const char *name, const std::vector<std::string> &list, float width)
{
	if (!known(name))
		return;
	label(text);
	char buf[256];
	SDL_strlcpy(buf, pref_string(name).c_str(), sizeof(buf));
	ImGui::PushID(name);
	ImGui::SetNextItemWidth(width);
	if (ImGui::InputText("##text", buf, sizeof(buf)))
		PrefsReplaceString(name, buf);
	ImGui::SameLine(0, 0);
	if (ImGui::BeginCombo("##list", NULL, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft)) {
		for (auto &s : list)
			if (ImGui::Selectable(s.c_str(), s == buf))
				PrefsReplaceString(name, s.c_str());
		ImGui::EndCombo();
	}
	ImGui::PopID();
}

// Editable list for a prefs item that can occur several times
static void pref_multi_list(const char *text, const char *name, const char *hint)
{
	if (!known(name))
		return;
	ImGui::PushID(name);
	std::vector<std::string> items;
	const char *s;
	for (int i = 0; (s = PrefsFindString(name, i)) != NULL; i++)
		items.push_back(s);
	int remove = -1;
	const float remove_w = ImGui::CalcTextSize("Remove").x + ImGui::GetStyle().FramePadding.x * 2;
	for (int i = 0; i < (int)items.size(); i++) {
		ImGui::PushID(i);
		if (i == 0)
			label(text);
		else
			ImGui::SetCursorPosX(label_column());
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(items[i].c_str());
		ImGui::SameLine(ImGui::GetContentRegionMax().x - remove_w);
		if (ImGui::Button("Remove"))
			remove = i;
		ImGui::PopID();
	}
	if (items.empty())
		label(text);
	else
		ImGui::SetCursorPosX(label_column());
	static char buf[256];
	static std::string buf_owner;
	if (buf_owner != name) {
		buf[0] = 0;
		buf_owner = name;
	}
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - remove_w - ImGui::GetStyle().ItemSpacing.x);
	bool enter = ImGui::InputTextWithHint("##new", hint, buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine();
	ImGui::BeginDisabled(buf[0] == 0);
	if ((ImGui::Button("Add", ImVec2(remove_w, 0)) || enter) && buf[0]) {
		PrefsAddString(name, buf);
		buf[0] = 0;
	}
	ImGui::EndDisabled();
	if (remove >= 0)
		PrefsRemoveItem(name, remove);
	ImGui::PopID();
}


/*
 *  "Volumes" pane
 */

struct Volume {
	std::string path;
	bool cdrom;
	bool scsi;		// on the emulated SCSI bus (scsidisk/scsicdrom)
	int scsi_id;	// 0..6, -1 = none
	std::string size;
	int uid;		// stable ImGui ID while rows move
	bool pass;		// a host CD/DVD drive passed through ("scsipass"), path = its name
	bool cd512;		// SCSI CD-ROM drive with 512-byte blocks (",512")
};

static std::vector<Volume> volumes;
static int selected_volume = -1;
static std::vector<std::string> floppies;
static int selected_floppy = -1;
static int create_size_mb = 500;		// "Create..." size

static std::string size_string(const std::string &path)
{
	if (path.compare(0, 5, "/dev/") == 0)
		return "";		// a host drive (SheepShaver's /dev/poll/cdrom)
	// A path without a folder: the emulator looks next to itself (SheepShaver
	// on macOS: next to the app), so look there too
	struct stat st;
	if (stat(path.c_str(), &st) != 0 && (path.find_first_of("/\\") != std::string::npos
		|| stat((program_dir() + "/" + path).c_str(), &st) != 0))
		return "Not found";
	if (S_ISDIR(st.st_mode))
		return "";
	double s = (double)st.st_size;
	const char *units[] = {"bytes", "KB", "MB", "GB", "TB"};
	int u = 0;
	while (s >= 1024 && u < 4) {
		s /= 1024;
		u++;
	}
	char buf[32];
	snprintf(buf, sizeof(buf), u ? "%.1f %s" : "%.0f %s", s, units[u]);
	return buf;
}

static bool has_ext(const std::string &path, const char *ext)
{
	size_t n = strlen(ext);
	return path.size() >= n && SDL_strcasecmp(path.c_str() + path.size() - n, ext) == 0;
}

static bool guess_cdrom(const std::string &path)
{
	return has_ext(path, ".iso") || has_ext(path, ".cue") || has_ext(path, ".toast") || has_ext(path, ".cdr");
}

// SCSI ID for a volume on the SCSI bus: the first hard disk gets ID 0, the
// first CD-ROM ID 3, the others the next free ID
static int free_scsi_id(int self, bool cdrom)
{
	bool used[7] = {false};
	for (int i = 0; i < (int)volumes.size(); i++)
		if (i != self && volumes[i].scsi && volumes[i].scsi_id >= 0 && volumes[i].scsi_id < 7)
			used[volumes[i].scsi_id] = true;
	int start = cdrom ? 3 : 0;
	for (int i = 0; i < 7; i++)
		if (!used[(start + i) % 7])
			return (start + i) % 7;
	return -1;
}

static void add_volume(const std::string &path, bool cdrom, bool scsi = false, int scsi_id = -1, bool pass = false, bool cd512 = false)
{
	for (auto &v : volumes)
		if (v.path == path && v.pass == pass)
			return;
	static int next_uid = 1;
	volumes.push_back({path, cdrom, scsi, scsi_id, pass ? "" : size_string(path), next_uid++, pass, cd512});
}

// A host CD/DVD drive on the emulated SCSI bus, at a CD-ROM ID
static void add_pass_drive(const std::string &spec)
{
	add_volume(spec, true, true, -1, true);
	Volume &v = volumes.back();
	if (v.pass && v.path == spec && v.scsi_id < 0)
		v.scsi_id = free_scsi_id((int)volumes.size() - 1, true);
}

static bool ends_with_512(const std::string &path)
{
	return path.size() > 4 && path.compare(path.size() - 4, 4, ",512") == 0;
}

static void add_floppy(const std::string &path)
{
	for (auto &f : floppies)
		if (f == path)
			return;
	floppies.push_back(path);
}

static void load_volumes(void)
{
	volumes.clear();
	const char *str;
	for (int i = 0; (str = PrefsFindString("disk", i)) != NULL; i++)
		add_volume(str, false);
	for (int i = 0; (str = PrefsFindString("cdrom", i)) != NULL; i++)
		add_volume(str, true);
	const char *scsi_types[] = {"scsidisk", "scsicdrom", "scsipass"};
	for (int t = 0; t < 3; t++)
		for (int i = 0; (str = PrefsFindString(scsi_types[t], i)) != NULL; i++) {
			int id = -1;
			if (str[0] >= '0' && str[0] <= '6' && str[1] == ':') {
				id = str[0] - '0';
				str += 2;
			}
			std::string path = str;
			bool cd512 = t == 1 && ends_with_512(path);
			if (cd512)
				path.resize(path.size() - 4);
			add_volume(path, t >= 1, true, id, t == 2, cd512);
		}
	// SCSI volumes without an ID in the prefs: as the emulator assigns them
	for (int i = 0; i < (int)volumes.size(); i++)
		if (volumes[i].scsi && volumes[i].scsi_id < 0)
			volumes[i].scsi_id = free_scsi_id(i, volumes[i].cdrom);

	floppies.clear();
	for (int i = 0; (str = PrefsFindString("floppy", i)) != NULL; i++)
		add_floppy(str);
}

#ifdef _WIN32
// Drive letter of a real host drive in the volume list ("E:\\"), else 0
static char volume_drive_letter(const Volume &v)
{
	const std::string &p = v.path;
	if (p.size() == 3 && p[1] == ':' && p[2] == '\\' && isalpha((unsigned char)p[0]))
		return toupper((unsigned char)p[0]);
	return 0;
}

#endif

static bool usb_id_on_scsi(const std::string &id);

static void store_volumes(void)
{
	const char *types[] = {"disk", "cdrom", "scsidisk", "scsicdrom", "scsipass", "floppy"};
	for (auto t : types)
		while (PrefsFindString(t))
			PrefsRemoveItem(t);
	for (auto &v : volumes) {
		if (v.scsi) {
			const char *name = v.pass ? "scsipass" : v.cdrom ? "scsicdrom" : "scsidisk";
			std::string str = v.path;
			if (v.cdrom && !v.pass && v.cd512)
				str += ",512";
			if (v.scsi_id >= 0 && v.scsi_id < 7)
				str = std::to_string(v.scsi_id) + ":" + str;
			PrefsAddString(name, str.c_str());
		} else
			PrefsAddString(v.cdrom ? "cdrom" : "disk", v.path.c_str());
	}
	for (auto &f : floppies)
		PrefsAddString("floppy", f.c_str());

	// A drive on the SCSI bus is not passed through as a USB device as well
	if (known("usbdevice")) {
		const char *str;
		for (int i = 0; (str = PrefsFindString("usbdevice", i)) != NULL; )
			if (usb_id_on_scsi(str))
				PrefsRemoveItem("usbdevice", i);
			else
				i++;
	}

#ifdef _WIN32
	// Host drives used as volumes stay out of "My Computer"
	if (known("extdrives")) {
		std::string drives = pref_string("extdrives");
		for (auto &v : volumes)
			if (char c = volume_drive_letter(v)) {
				size_t pos;
				while ((pos = drives.find(c)) != std::string::npos)
					drives.erase(pos, 1);
			}
		PrefsReplaceString("extdrives", drives.c_str());
	}
#endif
}

// Create an empty disk image of the given size
static bool create_volume(const std::string &path, int size_mb)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (f == NULL)
		return false;
	bool ok = fseek(f, (long)size_mb * 1024 * 1024 - 1, SEEK_SET) == 0 && fputc(0, f) != EOF;
	fclose(f);
	return ok;
}

// Real CD-ROM drives of the host
static std::vector<std::string> host_cdrom_drives(void)
{
	std::vector<std::string> list;
#ifdef _WIN32
	char root[4] = "X:\\";
	for (char c = 'C'; c <= 'Z'; c++) {
		root[0] = c;
		if (GetDriveTypeA(root) == DRIVE_CDROM)
			list.push_back(root);
	}
#endif
	return list;
}

#if !defined(__APPLE__) && !defined(_WIN32)
// CD/DVD drives for "scsipass": not supported here
std::vector<HostDrive> host_pass_drives(void)
{
	return std::vector<HostDrive>();
}
#endif

// The host CD/DVD drives, listed once (again by the USB pane's "Refresh")
static std::vector<HostDrive> pass_drives;
static bool pass_drives_loaded = false;

static const std::vector<HostDrive> &pass_drive_list(bool reload = false)
{
	if (!pass_drives_loaded || reload) {
		pass_drives = host_pass_drives();
		pass_drives_loaded = true;
	}
	return pass_drives;
}

// USB ID of the drive a "scsipass" value selects (as the emulator picks it:
// the first drive whose name contains the value), empty if not on USB
static std::string pass_usb_id(const std::string &spec)
{
	for (auto &d : pass_drive_list()) {
		bool match = spec.empty() || spec == "auto";
		for (size_t i = 0; !match && i + spec.size() <= d.name.size(); i++)
			match = SDL_strncasecmp(d.name.c_str() + i, spec.c_str(), spec.size()) == 0;
		if (match)
			return d.usb_id;
	}
	return "";
}

// A host drive in the volume list (on the SCSI bus) is this USB device
static bool usb_id_on_scsi(const std::string &id)
{
	for (auto &v : volumes)
		if (v.pass && !id.empty() && SDL_strcasecmp(pass_usb_id(v.path).c_str(), id.c_str()) == 0)
			return true;
	return false;
}

// SheepShaver's USB passthrough takes this USB device ("usbuim" with a
// matching "usbdevice")
static bool usb_id_passed(const std::string &id)
{
	if (id.empty() || !known("usbdevice") || !PrefsFindBool("usbuim"))
		return false;
	const char *str;
	for (int i = 0; (str = PrefsFindString("usbdevice", i)) != NULL; i++)
		if (SDL_strcasecmp(str, id.c_str()) == 0)
			return true;
	return false;
}

// Rows of a list: no change on mouse-over, the selection color when clicked or selected
static bool list_row(const char *id, bool selected)
{
	const ImVec4 sel_color(0.26f, 0.59f, 0.98f, 0.35f);
	ImGui::PushStyleColor(ImGuiCol_Header, sel_color);
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, selected ? sel_color : ImVec4(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_HeaderActive, sel_color);
	bool clicked = ImGui::Selectable(id, selected, ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_SpanAllColumns, ImVec2(0, ImGui::GetFrameHeight()));
	ImGui::PopStyleColor(3);
	return clicked;
}

static void volume_list(void)
{
	// Drag a row to reorder, drop files from the desktop onto the window to add them
	const float list_h = ImGui::GetFrameHeightWithSpacing() * 7.5f;
	ImGuiTableFlags flags = ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
	if (ImGui::BeginTable("volumes", 6, flags, ImVec2(0, list_h))) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("CD-ROM", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("SCSI", ImGuiTableColumnFlags_WidthFixed);
		// ID: wide enough for the ID drop-down, also before any volume is on SCSI
		ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, ui_em() * 3);
		// "512": a SCSI CD-ROM drive that uses 512-byte blocks
		ImGui::TableSetupColumn("512", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed);
		// Headers: centered over the tick boxes and the ID
		ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
		for (int c = 0; c < 6; c++) {
			ImGui::TableSetColumnIndex(c);
			const char *name = ImGui::TableGetColumnName(c);
			if (c >= 1 && c <= 4)
				center_in_cell(ImGui::CalcTextSize(name).x);
			ImGui::TableHeader(name);
		}

		int swap_a = -1, swap_b = -1;	// row moved by dragging, done after drawing
		for (int i = 0; i < (int)volumes.size(); i++) {
			Volume &v = volumes[i];
			ImGui::PushID(v.uid);
			ImGui::TableNextRow();

			ImGui::TableNextColumn();
			float w = ImGui::GetContentRegionAvail().x;
			ImVec2 pos = ImGui::GetCursorPos();
			if (list_row("##row", selected_volume == i))
				selected_volume = i;
			// Reorder by dragging
			if (ImGui::IsItemActive() && !ImGui::IsItemHovered()) {
				int next = i + (ImGui::GetMouseDragDelta(0).y < 0 ? -1 : 1);
				if (next >= 0 && next < (int)volumes.size()) {
					swap_a = i;
					swap_b = next;
					ImGui::ResetMouseDragDelta();
				}
			}
			ImGui::SetCursorPos(ImVec2(pos.x, pos.y + ImGui::GetStyle().FramePadding.y));
			path_text(v.pass ? "Host drive " + v.path : v.path, w);

			// A host drive is always a CD-ROM drive on the SCSI bus
			ImGui::BeginDisabled(v.pass);
			ImGui::TableNextColumn();
			if (cell_checkbox("##cd", &v.cdrom) && v.scsi)
				v.scsi_id = free_scsi_id(i, v.cdrom);		// SCSI CD-ROM drive: a CD-ROM ID

			// "SCSI": the image is a whole disk on the emulated SCSI bus, which
			// HD SC Setup or Drive Setup can initialize, or with CD-ROM ticked
			// too, a CD in a SCSI CD-ROM drive
			ImGui::TableNextColumn();
			if (cell_checkbox("##scsi", &v.scsi))
				v.scsi_id = v.scsi ? free_scsi_id(i, v.cdrom) : -1;
			ImGui::EndDisabled();

			// SCSI ID 0-6; a volume that had the new ID gets the old one
			ImGui::TableNextColumn();
			if (v.scsi) {
				char cur[4];
				snprintf(cur, sizeof(cur), "%d", v.scsi_id);
				center_in_cell(ui_em() * 3);
				ImGui::SetNextItemWidth(ui_em() * 3);
				if (ImGui::BeginCombo("##id", v.scsi_id >= 0 ? cur : "")) {
					for (int id = 0; id < 7; id++) {
						char lab[4];
						snprintf(lab, sizeof(lab), "%d", id);
						if (ImGui::Selectable(lab, id == v.scsi_id) && id != v.scsi_id) {
							for (auto &o : volumes)
								if (o.scsi && o.scsi_id == id)
									o.scsi_id = v.scsi_id;
							v.scsi_id = id;
						}
					}
					ImGui::EndCombo();
				}
			}

			// 512-byte blocks, as many older SCSI CD-ROM drives (A/UX needs
			// one); 2048 otherwise, as Mac OS X CDs need to start up
			ImGui::TableNextColumn();
			if (v.scsi && v.cdrom && !v.pass)
				cell_checkbox("##512", &v.cd512);

			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(v.size.c_str());
			ImGui::PopID();
		}
		ImGui::EndTable();
		// Hint in the free space at the bottom of the list
		{
			const char *hint = "Drag rows to reorder; drop image files on the window to add them.";
			ImVec2 max = ImGui::GetItemRectMax(), min = ImGui::GetItemRectMin();
			float rows_h = ImGui::GetFrameHeightWithSpacing() * (volumes.size() + 2);
			if (max.y - min.y > rows_h)
				ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + ImGui::GetStyle().FramePadding.x, max.y - ui_em() - ImGui::GetStyle().FramePadding.y * 2),
					ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
		}
		if (swap_a >= 0) {
			std::swap(volumes[swap_a], volumes[swap_b]);
			selected_volume = swap_b;
		}
	}

	static const char *vol_buttons[] = {"Add...", "Create...", "Remove"};
	bool have_sel = selected_volume >= 0 && selected_volume < (int)volumes.size();
	switch (button_row(vol_buttons, 3, have_sel ? -1 : 2)) {
		case 0:
			open_dialog(DLG_ADD_VOLUME);
			break;
		case 1:
			ImGui::OpenPopup("Create Volume");
			break;
		case 2:
			volumes.erase(volumes.begin() + selected_volume);
			selected_volume = -1;
			break;
	}

	if (ImGui::BeginPopupModal("Create Volume", NULL, ImGuiWindowFlags_AlwaysAutoResize)) {
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("Size");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(ui_em() * 8);
		ImGui::InputInt("##size", &create_size_mb, 100, 1000);
		create_size_mb = create_size_mb < 1 ? 1 : create_size_mb > 2047 ? 2047 : create_size_mb;
		ImGui::SameLine();
		ImGui::TextUnformatted("MB");
		static const char *buttons[] = {"Choose Location...", "Cancel"};
		switch (button_row(buttons, 2)) {
			case 0:
				open_dialog(DLG_CREATE_VOLUME);
				ImGui::CloseCurrentPopup();
				break;
			case 1:
				ImGui::CloseCurrentPopup();
				break;
		}
		ImGui::EndPopup();
	}
}

/*
 *  "Floppy Disks" pane
 */

static void floppy_pane(void)
{
	// The list fills the pane, above the buttons
	ImGuiTableFlags flags = ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
	float list_h = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing();
	if (ImGui::BeginTable("floppies", 2, flags, ImVec2(0, list_h))) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableHeadersRow();
		// Drag a row to reorder: the first floppy is in drive 1, the one the
		// Mac starts up from. Rows are identified by path (no duplicates), so
		// the dragged row stays active while it moves.
		int swap_a = -1, swap_b = -1;
		for (int i = 0; i < (int)floppies.size(); i++) {
			ImGui::PushID(floppies[i].c_str());
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			float w = ImGui::GetContentRegionAvail().x;
			ImVec2 pos = ImGui::GetCursorPos();
			if (list_row("##row", selected_floppy == i))
				selected_floppy = i;
			if (ImGui::IsItemActive() && !ImGui::IsItemHovered()) {
				int next = i + (ImGui::GetMouseDragDelta(0).y < 0 ? -1 : 1);
				if (next >= 0 && next < (int)floppies.size()) {
					swap_a = i;
					swap_b = next;
					ImGui::ResetMouseDragDelta();
				}
			}
			ImGui::SetCursorPos(ImVec2(pos.x, pos.y + ImGui::GetStyle().FramePadding.y));
			path_text(floppies[i], w);
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(size_string(floppies[i]).c_str());
			ImGui::PopID();
		}
		ImGui::EndTable();
		// Hint in the free space at the bottom of the list
		{
			const char *hint = "Drag rows to reorder; the Mac starts up from the first floppy.";
			ImVec2 max = ImGui::GetItemRectMax(), min = ImGui::GetItemRectMin();
			float rows_h = ImGui::GetFrameHeightWithSpacing() * (floppies.size() + 2);
			if (max.y - min.y > rows_h)
				ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + ImGui::GetStyle().FramePadding.x, max.y - ui_em() - ImGui::GetStyle().FramePadding.y * 2),
					ImGui::GetColorU32(ImGuiCol_TextDisabled), hint);
		}
		if (swap_a >= 0) {
			std::swap(floppies[swap_a], floppies[swap_b]);
			selected_floppy = swap_b;
		}
	}
	static const char *buttons[] = {"Add...", "Remove"};
	bool have_sel = selected_floppy >= 0 && selected_floppy < (int)floppies.size();
	ImGui::PushID("floppy");
	switch (button_row(buttons, 2, have_sel ? -1 : 1)) {
		case 0:
			open_dialog(DLG_ADD_FLOPPY);
			break;
		case 1:
			floppies.erase(floppies.begin() + selected_floppy);
			selected_floppy = -1;
			break;
	}
	ImGui::PopID();
}

#ifdef _WIN32
// "extdrives": the letters of the host drives shown in "My Computer"; one
// tick box per drive that exists now (drive types as in posix_emu.cpp).
// A drive in the volume list (a host CD-ROM drive) is left out: the Mac
// already has it as a CD-ROM.
static void drive_checkboxes(void)
{
	if (!known("extdrives"))
		return;
	std::string drives = pref_string("extdrives");
	label("Drives");
	bool first = true;
	for (char c = 'A'; c <= 'Z'; c++) {
		char root[4] = {c, ':', '\\', 0};
		switch (GetDriveTypeA(root)) {
			case DRIVE_FIXED: case DRIVE_REMOTE: case DRIVE_RAMDISK:
			case DRIVE_REMOVABLE: case DRIVE_CDROM:
				break;
			default:
				continue;
		}
		bool in_volumes = false;
		for (auto &v : volumes)
			in_volumes |= volume_drive_letter(v) == c;
		if (in_volumes)
			continue;
		if (!first)
			ImGui::SameLine();
		first = false;
		char lab[4] = {c, ':', 0};
		bool on = drives.find(c) != std::string::npos;
		if (checkbox(lab, &on)) {
			if (on)
				drives += c;
			else
				drives.erase(drives.find(c), 1);
			PrefsReplaceString("extdrives", drives.c_str());
		}
	}
}
#endif

static void volumes_pane(void)
{
	volume_list();

	// "Boot From": any, the CD-ROM, or a device on the SCSI bus
	section("Startup");
	{
		int bootdriver = PrefsFindInt32("bootdriver");
		int bootscsi = PrefsFindInt32("bootscsi");
		int cur = 0;
		if (bootscsi >= 0 && bootscsi < 7)
			cur = 2 + bootscsi;
		else if (bootdriver == CDROM_REF_NUM)
			cur = 1;
		std::vector<std::string> items = {"Any", "CD-ROM"};
		for (int id = 0; id < 7; id++) {
			std::string lab = "SCSI " + std::to_string(id);
			for (auto &v : volumes)
				if (v.scsi && v.scsi_id == id) {
					size_t slash = v.pass ? std::string::npos : v.path.find_last_of("/\\");
					lab += " (" + v.path.substr(slash == std::string::npos ? 0 : slash + 1) + ")";
				}
			items.push_back(lab);
		}
		label("Boot From");
		ImGui::SetNextItemWidth(ui_em() * 16);
		if (ImGui::BeginCombo("##boot", items[cur].c_str())) {
			for (int i = 0; i < (int)items.size(); i++)
				if (ImGui::Selectable(items[i].c_str(), i == cur)) {
					PrefsReplaceInt32("bootdriver", i == 1 ? CDROM_REF_NUM : 0);
					PrefsReplaceInt32("bootscsi", i >= 2 ? i - 2 : -1);
				}
			ImGui::EndCombo();
		}
	}

	section("CD-ROM", {"nocdrom", "pollmedia"});
	pref_checkbox("Disable CD-ROM Driver", "nocdrom");
	pref_checkbox("Try to automatically detect new removable media", "pollmedia");
	static std::vector<std::string> drives = host_cdrom_drives();
	if (!drives.empty()) {
		static int drive = 0;
		label("Host CD-ROM Drive");
		ImGui::SetNextItemWidth(ui_em() * 6);
		ImGui::Combo("##drive", &drive, [](void *, int i) { return drives[i].c_str(); }, NULL, (int)drives.size());
		ImGui::SameLine();
		if (ImGui::Button("Add to Volumes"))
			add_volume(drives[drive], true);
	}

	// A host CD/DVD drive on the emulated SCSI bus: the Mac sends it raw SCSI
	// commands, so it can burn discs (Toast, Disc Burner) and see the disc as
	// a SCSI device; the host can't use the drive while the emulator runs
	// A drive that is passed through as a USB device (USB pane) can't be added
	if (known("scsipass") && !pass_drive_list().empty()) {
		section("SCSI Passthrough");
		static int pass = 0;
		if (pass >= (int)pass_drives.size())
			pass = 0;
		label("Host CD/DVD Drive");
		ImGui::SetNextItemWidth(ui_em() * 16);
		ImGui::Combo("##pass", &pass, [](void *, int i) { return pass_drives[i].name.c_str(); }, NULL, (int)pass_drives.size());
		ImGui::SameLine();
		const HostDrive &d = pass_drives[pass];
		bool added = false;
		for (auto &v : volumes)
			added |= v.pass && v.path == d.spec;
		bool usb = usb_id_passed(d.usb_id);
		ImGui::BeginDisabled(added || usb);
		if (ImGui::Button("Add to SCSI Bus"))
			add_pass_drive(d.spec);
		ImGui::EndDisabled();
		if (usb) {
			ImGui::SameLine();
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("Passed through as a USB device");
		}
	}


	section("Shared Folder", {"extfs", "enableextfs"});
#ifdef _WIN32
	// Windows: a "My Computer" icon on the Mac desktop with the host's drives
	// in it ("extfs" is not used: the emulator empties it at startup)
	pref_checkbox("Enable \"My Computer\" icon on your desktop", "enableextfs");
	ImGui::BeginDisabled(!PrefsFindBool("enableextfs"));
	drive_checkboxes();
#else
	// Empty: no shared folder (the emulator finds no folder and leaves the
	// volume out; the item stays in the prefs, so the "/" default doesn't return)
	pref_path("Folder", "extfs", true, "Off (no shared folder)");
	ImGui::BeginDisabled(pref_string("extfs").empty());
#endif
#ifdef __APPLE__
	static const IntChoice encodings[] = {
		{0, "Western (Mac OS Roman)"}, {1, "Japanese"}, {2, "Chinese (Traditional)"},
		{3, "Korean"}, {4, "Arabic"}, {5, "Hebrew"}, {6, "Greek"}, {7, "Cyrillic"},
		{25, "Chinese (Simplified)"}, {29, "Central European"},
	};
	pref_int_combo("File Name Encoding", "name_encoding", encodings, IM_ARRAYSIZE(encodings));
#endif
	ImGui::EndDisabled();

#ifdef __linux__
	// Real SCSI devices of the host (Linux generic SCSI, /dev/sg*)
	section("Host SCSI Devices");
	for (int id = 0; id < 7; id++) {
		char name[8], text[16];
		snprintf(name, sizeof(name), "scsi%d", id);
		snprintf(text, sizeof(text), "SCSI ID %d", id);
		pref_text(text, name);
	}
#endif
}


/*
 *  "Display & Sound" pane
 */

static void display_pane(void)
{
	section("Display");
	{
		// "screen": win/<width>/<height> or dga/<width>/<height> (full screen)
		std::string screen = pref_string("screen");
		bool full = false;
		int w = 640, h = 480;
		if (sscanf(screen.c_str(), "win/%d/%d", &w, &h) == 2)
			full = false;
		else if (sscanf(screen.c_str(), "dga/%d/%d", &w, &h) == 2)
			full = true;
		bool changed = false;

		label("Mode");
		const char *modes[] = {"Window", "Full Screen"};
		int mode = full;
		ImGui::SetNextItemWidth(ui_em() * 10);
		if (ImGui::Combo("##mode", &mode, modes, 2)) {
			full = mode;
			changed = true;
		}

		static const struct { int w, h; } sizes[] = {
			{512, 384}, {640, 480}, {800, 600}, {1024, 768}, {1280, 800},
			{1440, 900}, {1600, 1200}, {1920, 1080}, {0, 0},
		};
		// Presets, "Maximum" (0 x 0) and "Custom...": only then the width and
		// height fields; stays custom while typing, even when the numbers
		// happen to match a preset
		bool preset = false;
		for (auto &s : sizes)
			preset |= s.w == w && s.h == h;
		static int custom = -1;		// -1: not known yet
		if (custom < 0)
			custom = !preset;
		label("Size");
		char cur[32];
		if (custom)
			strcpy(cur, "Custom...");
		else if (w == 0 && h == 0)
			strcpy(cur, "Maximum");
		else
			snprintf(cur, sizeof(cur), "%d x %d", w, h);
		ImGui::SetNextItemWidth(ui_em() * 10);
		if (ImGui::BeginCombo("##size", cur, ImGuiComboFlags_HeightLargest)) {
			for (auto &s : sizes) {
				char lab[32];
				if (s.w == 0)
					strcpy(lab, "Maximum");
				else
					snprintf(lab, sizeof(lab), "%d x %d", s.w, s.h);
				if (ImGui::Selectable(lab, !custom && s.w == w && s.h == h)) {
					w = s.w;
					h = s.h;
					custom = 0;
					changed = true;
				}
			}
			if (ImGui::Selectable("Custom...", custom))
				custom = 1;
			ImGui::EndCombo();
		}
		if (custom) {
			ImGui::SameLine();
			ImGui::SetNextItemWidth(ui_em() * 4);
			if (ImGui::InputInt("##w", &w, 0, 0))
				changed = true;
			ImGui::SameLine();
			ImGui::TextUnformatted("x");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(ui_em() * 4);
			if (ImGui::InputInt("##h", &h, 0, 0))
				changed = true;
		}
		if (changed) {
			char str[64];
			snprintf(str, sizeof(str), "%s/%d/%d", full ? "dga" : "win", w < 0 ? 0 : w, h < 0 ? 0 : h);
			PrefsReplaceString("screen", str);
		}
	}
	static const IntChoice rates[] = {
		{12, "5 Hz"}, {8, "7.5 Hz"}, {6, "10 Hz"}, {4, "15 Hz"}, {2, "30 Hz"}, {1, "60 Hz"}, {0, "Dynamic"},
	};
	pref_int_combo("Refresh Rate", "frameskip", rates, IM_ARRAYSIZE(rates), ui_em() * 10);
	pref_text("Window Title", "title");

	section("Scaling");
	static const StringChoice mags[] = {
		{"", "None"}, {"1.5", "1.5 x"}, {"2", "2 x"}, {"3", "3 x"}, {"4", "4 x"},
	};
	pref_string_combo("Magnification", "mag_rate", mags, IM_ARRAYSIZE(mags), ui_em() * 10);
	pref_checkbox("Scale by whole numbers only", "scale_integer");
	pref_checkbox("Sharp pixels (no smoothing)", "scale_nearest");

	section("Acceleration", {"gfxaccel", "rave"});
	pref_checkbox("QuickDraw acceleration", "gfxaccel");
	pref_checkbox("3D acceleration (RAVE; needs SheepShaver RAVE in the Extensions folder)", "rave");
	ImGui::BeginDisabled(known("rave") && !PrefsFindBool("rave"));
	pref_checkbox("Draw 3D on the graphics card (else in software)", "ravegpu");
	ImGui::EndDisabled();

	section("Renderer", {"sdlrender", "sdl_vsync"});
	static const StringChoice renderers[] = {
		{"", "Automatic"},
		{"software", "Software"},
		{"opengl", "OpenGL"},
#ifdef _WIN32
		{"direct3d", "Direct3D 9"},
		{"direct3d11", "Direct3D 11"},
		{"direct3d12", "Direct3D 12"},
#endif
#ifdef __APPLE__
		{"metal", "Metal"},
#endif
		{"vulkan", "Vulkan"},
	};
	pref_string_combo("Renderer", "sdlrender", renderers, IM_ARRAYSIZE(renderers), ui_em() * 10);
	pref_checkbox("Wait for vertical sync", "sdl_vsync");

	section("Sound");
	pref_checkbox("Sound output", "nosound", true);
	ImGui::BeginDisabled(PrefsFindBool("nosound"));
	static const IntChoice buffers[] = {
		{0, "4096 samples (fewest dropouts)"}, {1, "2048 samples"}, {2, "1024 samples"}, {3, "512 samples (lowest delay)"},
	};
	pref_int_combo("Buffer", "sound_buffer", buffers, IM_ARRAYSIZE(buffers));
	ImGui::EndDisabled();
	if (known("soundingain")) {
		label("Input Boost");
		int gain = PrefsFindInt32("soundingain");
		ImGui::SetNextItemWidth(ui_em() * 16);
		if (ImGui::SliderInt("##soundingain", &gain, 100, 400, "%d %%"))
			PrefsReplaceInt32("soundingain", gain);
	}
#ifdef __linux__
	pref_text("Output Device", "dsp");
	pref_text("Mixer Device", "mixer");
#endif
}


/*
 *  "Keyboard & Mouse" pane
 */

static void input_pane(void)
{
	section("Keyboard");
	// Gestalt keyboard types (the ADB handler ID the emulated keyboard reports)
	static const IntChoice kbd_types[] = {
		{5, "Apple Standard (US)"}, {8, "Apple Standard (ISO)"},
		{4, "Apple Extended (US)"}, {9, "Apple Extended (ISO)"},
		{10, "Apple Keyboard II (US)"}, {11, "Apple Keyboard II (ISO)"},
		{15, "Apple Adjustable (US)"}, {16, "Apple Adjustable (ISO)"}, {17, "Apple Adjustable (JIS)"},
		{12, "PowerBook (US)"}, {13, "PowerBook (ISO)"},
		{24, "PowerBook Extended (US)"}, {20, "PowerBook Extended (ISO)"}, {21, "PowerBook Extended (JIS)"},
	};
	pref_int_combo("Keyboard Type", "keyboardtype", kbd_types, IM_ARRAYSIZE(kbd_types));
	pref_checkbox("Use raw keycodes", "keycodes");
	ImGui::BeginDisabled(!PrefsFindBool("keycodes"));
	pref_path("Keycode File", "keycodefile");
	ImGui::EndDisabled();
	pref_checkbox("Swap Option and Command keys", "swap_opt_cmd");
	pref_checkbox("Keep the Windows key from opening the Start menu", "reservewindowskey");

	section("Hotkeys", {"hotkey"});
	if (known("hotkey")) {
		// "hotkey": bit 0 Ctrl, bit 1 Alt/Option, bit 2 Windows/Command; 0 = Ctrl
		int hotkey = PrefsFindInt32("hotkey");
		if (hotkey == 0)
			hotkey = 1;
#if defined(__APPLE__)
		const char *keys[] = {"Control", "Option", "Command"};
#elif defined(_WIN32)
		const char *keys[] = {"Ctrl", "Alt", "Windows"};
#else
		const char *keys[] = {"Ctrl", "Alt", "Super"};
#endif
		label("Modifier Keys");
		for (int i = 0; i < 3; i++) {
			if (i)
				ImGui::SameLine();
			bool b = hotkey & (1 << i);
			if (checkbox(keys[i], &b)) {
				hotkey = b ? hotkey | (1 << i) : hotkey & ~(1 << i);
				PrefsReplaceInt32("hotkey", hotkey ? hotkey : 1);
			}
		}
	}

	section("Mouse");
	static const IntChoice wheel_modes[] = {
		{0, "Page Up/Down"}, {1, "Cursor Up/Down"},
	};
	pref_int_combo("Mouse Wheel", "mousewheelmode", wheel_modes, IM_ARRAYSIZE(wheel_modes), ui_em() * 10);
	ImGui::BeginDisabled(PrefsFindInt32("mousewheelmode") != 1);
	pref_int("Lines per Step", "mousewheellines", 1, 100);
	ImGui::EndDisabled();
	pref_checkbox("Capture the mouse at startup", "init_grab");
	pref_checkbox("Hardware mouse cursor", "hardcursor");
}


/*
 *  "Serial & Network" pane
 */

// Names for the serial port drop-down
static std::vector<std::string> serial_port_names(void)
{
	std::vector<std::string> list;
#ifdef _WIN32
	const char *names[] = {"COM1", "COM2", "COM3", "COM4", "COM5", "COM6",
		"LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "FILE", "MIDI"};
	for (auto n : names)
		list.push_back(n);
#else
	list.push_back("midi");
	if (DIR *d = opendir("/dev")) {
		while (struct dirent *e = readdir(d)) {
#ifdef __APPLE__
			if (strncmp(e->d_name, "cu.", 3) == 0)
#else
			if (strncmp(e->d_name, "ttyS", 4) == 0 || strncmp(e->d_name, "ttyUSB", 6) == 0)
#endif
				list.push_back(std::string("/dev/") + e->d_name);
		}
		closedir(d);
	}
#endif
	return list;
}

static void serial_port(const char *title, const char *port, int n)
{
	static std::vector<std::string> names = serial_port_names();
	section(title);
	pref_text_with_list("Port", port, names, ui_em() * 14);
	std::string p = pref_string(port);
	char file[16], out[16], in[16];
	snprintf(file, sizeof(file), "portfile%d", n);
	snprintf(out, sizeof(out), "midiout%d", n);
	snprintf(in, sizeof(in), "midiin%d", n);
	if (SDL_strcasecmp(p.c_str(), "FILE") == 0)
		pref_path("Output File", file);
	if (SDL_strcasecmp(p.c_str(), "MIDI") == 0) {
		pref_text("MIDI Out", out);
		pref_text("MIDI In", in);
	}
}

#ifdef __APPLE__
// "en0 (Ethernet)": the BSD name with the name macOS shows for it
static std::string mac_interface_name(const char *bsd)
{
	std::string name = bsd;
	CFArrayRef all = SCNetworkInterfaceCopyAll();
	if (all == NULL)
		return name;
	for (CFIndex i = 0; i < CFArrayGetCount(all); i++) {
		SCNetworkInterfaceRef ifc = (SCNetworkInterfaceRef)CFArrayGetValueAtIndex(all, i);
		CFStringRef b = SCNetworkInterfaceGetBSDName(ifc);
		CFStringRef d = SCNetworkInterfaceGetLocalizedDisplayName(ifc);
		char buf[256];
		if (b && d && CFStringGetCString(b, buf, sizeof(buf), kCFStringEncodingUTF8) && strcmp(buf, bsd) == 0
			&& CFStringGetCString(d, buf, sizeof(buf), kCFStringEncodingUTF8)) {
			name += std::string(" (") + buf + ")";
			break;
		}
	}
	CFRelease(all);
	return name;
}
#endif

// Network interfaces for the "ether" drop-down; on Windows every TAP-Windows
// adapter is its own entry ("tap" plus the adapter's GUID in "etherguid")
struct NetInterface {
	std::string ether, guid, text;
};

static std::vector<NetInterface> net_interfaces(void)
{
	std::vector<NetInterface> list;
	list.push_back({"", "", "None"});
	list.push_back({"slirp", "", "NAT (slirp)"});
#ifdef _WIN32
	list.push_back({"router", "", "NAT (router module)"});
	if (const TCHAR *taps = ether_tap_devices()) {
		for (const TCHAR *g = taps; *g; g += _tcslen(g) + 1) {
			const TCHAR *name = ether_guid_to_name(g);
			list.push_back({"tap", to_string(g), "TAP: " + (name ? to_string(name) : to_string(g))});
		}
		free((void *)taps);
	}
#elif defined(__APPLE__)
	// vmnet (the emulator asks for an administrator password to use it)
	list.push_back({"vmnet-shared", "", "vmnet: shared (NAT through macOS)"});
	list.push_back({"vmnet-host", "", "vmnet: host only"});
	if (__builtin_available(macOS 11.0, *)) {
		if (xpc_object_t ifs = vmnet_copy_shared_interface_list()) {
			for (size_t i = 0; i < xpc_array_get_count(ifs); i++) {
				const char *bsd = xpc_array_get_string(ifs, i);
				if (bsd == NULL)
					continue;
				list.push_back({std::string("vmnet-bridged:") + bsd, "", "vmnet: bridged to " + mac_interface_name(bsd)});
			}
			xpc_release(ifs);
		}
	}
	list.push_back({"etherhelper", "", "Ethernet (etherhelper)"});
#else
	// TAP interfaces that exist now, and tap0 (created on demand)
	bool have_tap0 = false;
	if (DIR *d = opendir("/sys/class/net")) {
		while (struct dirent *e = readdir(d))
			if (strncmp(e->d_name, "tap", 3) == 0) {
				list.push_back({e->d_name, "", std::string("TAP: ") + e->d_name});
				have_tap0 |= strcmp(e->d_name, "tap0") == 0;
			}
		closedir(d);
	}
	if (!have_tap0)
		list.push_back({"tap0", "", "TAP: tap0"});
	list.push_back({"tun", "", "TUN interface"});
	list.push_back({"vde", "", "VDE switch"});
#endif
	return list;
}

// Port forwarding for slirp ("redir": "tcp|udp:<host port>:<Mac address>:<Mac port>",
// an empty address is the Mac's own): four rules where only the ports are
// entered. Rules with an address of their own are kept as they are.
struct PortRule {
	bool udp;
	char host[8], mac[8];
};

static const int NUM_PORT_RULES = 4;
static PortRule port_rules[NUM_PORT_RULES];
static std::vector<std::string> other_redirs;
static bool port_rules_loaded = false;

static void load_port_rules(void)
{
	memset(port_rules, 0, sizeof(port_rules));
	other_redirs.clear();
	int n = 0;
	const char *str;
	for (int i = 0; (str = PrefsFindString("redir", i)) != NULL; i++) {
		std::vector<std::string> f;
		std::string s = str;
		size_t start = 0, colon;
		while ((colon = s.find(':', start)) != std::string::npos && f.size() < 3) {
			f.push_back(s.substr(start, colon - start));
			start = colon + 1;
		}
		f.push_back(s.substr(start));
		bool simple = f.size() == 4 && f[2].empty() && (f[0] == "tcp" || f[0] == "udp" || f[0].empty())
			&& atoi(f[1].c_str()) > 0 && atoi(f[3].c_str()) > 0 && f[1].size() < 8 && f[3].size() < 8;
		if (simple && n < NUM_PORT_RULES) {
			port_rules[n].udp = f[0] == "udp";
			SDL_strlcpy(port_rules[n].host, f[1].c_str(), sizeof(port_rules[n].host));
			SDL_strlcpy(port_rules[n].mac, f[3].c_str(), sizeof(port_rules[n].mac));
			n++;
		} else
			other_redirs.push_back(s);
	}
	port_rules_loaded = true;
}

// Rules with both ports set become "redir" items
static void store_port_rules(void)
{
	while (PrefsFindString("redir"))
		PrefsRemoveItem("redir");
	for (auto &r : port_rules) {
		int host = atoi(r.host), mac = atoi(r.mac);
		if (host > 0 && host < 65536 && mac > 0 && mac < 65536) {
			char str[32];
			snprintf(str, sizeof(str), "%s:%d::%d", r.udp ? "udp" : "tcp", host, mac);
			PrefsAddString("redir", str);
		}
	}
	for (auto &o : other_redirs)
		PrefsAddString("redir", o.c_str());
}

static void port_forwarding(void)
{
	if (!known("redir"))
		return;
	if (!port_rules_loaded)
		load_port_rules();
	const float port_w = ui_em() * 5;
	bool changed = false;
	for (int i = 0; i < NUM_PORT_RULES; i++) {
		PortRule &r = port_rules[i];
		ImGui::PushID(i);
		if (i == 0)
			label("Port Forwarding");
		else
			ImGui::SetCursorPosX(label_column());
		int proto = r.udp;
		const char *protos[] = {"TCP", "UDP"};
		ImGui::SetNextItemWidth(ui_em() * 5);
		if (ImGui::Combo("##proto", &proto, protos, 2)) {
			r.udp = proto;
			changed = true;
		}
		ImGui::SameLine();
		ImGui::SetNextItemWidth(port_w);
		changed |= ImGui::InputTextWithHint("##host", "Host port", r.host, sizeof(r.host), ImGuiInputTextFlags_CharsDecimal);
		ImGui::SameLine();
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted("to Mac port");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(port_w);
		changed |= ImGui::InputTextWithHint("##mac", "Mac port", r.mac, sizeof(r.mac), ImGuiInputTextFlags_CharsDecimal);
		ImGui::PopID();
	}
	if (changed)
		store_port_rules();
}

struct HostPrinter {
	std::string name;	// "printer" value
	std::string text;	// as shown
};

// The host's printers, the default one first
static std::vector<HostPrinter> host_printers(void)
{
	std::vector<HostPrinter> list;
#if defined(HAVE_CUPS)
	cups_dest_t *dests = NULL;
	int n = cupsGetDests2(CUPS_HTTP_DEFAULT, &dests);
	for (int i = 0; i < n; i++) {
		if (dests[i].instance)
			continue;
		const char *info = cupsGetOption("printer-info", dests[i].num_options, dests[i].options);
		HostPrinter p = {dests[i].name, info && *info ? info : dests[i].name};
		if (dests[i].is_default)
			list.insert(list.begin(), p);
		else
			list.push_back(p);
	}
	cupsFreeDests(n, dests);
#elif defined(_WIN32)
	DWORD need = 0, count = 0;
	EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL, 4, NULL, 0, &need, &count);
	if (need) {
		std::vector<BYTE> buf(need);
		if (EnumPrintersW(PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS, NULL, 4, &buf[0], need, &need, &count)) {
			wchar_t def[512];
			DWORD dn = 512;
			if (!GetDefaultPrinterW(def, &dn))
				def[0] = 0;
			PRINTER_INFO_4W *pi = (PRINTER_INFO_4W *)&buf[0];
			for (DWORD i = 0; i < count; i++) {
				char name[512];
				WideCharToMultiByte(CP_UTF8, 0, pi[i].pPrinterName, -1, name, sizeof(name), NULL, NULL);
				HostPrinter p = {name, name};
				if (wcscmp(pi[i].pPrinterName, def) == 0)
					list.insert(list.begin(), p);
				else
					list.push_back(p);
			}
		}
	}
#endif
	return list;
}

// "Host Printer": the Mac prints on a host printer, or into PDFs, through the
// "Host Printer" printer driver (from Host Printer.img) chosen in the Chooser
static void host_printer(void)
{
	if (!known("printer"))
		return;
	section("Host Printer", {"printer", "printdir"});
	static std::vector<HostPrinter> printers = host_printers();
	std::string cur = pref_string("printer");
	std::string shown = cur;
	if (cur.empty() || cur == "none")
		shown = "Off";
	else if (cur == "default")
		shown = printers.empty() ? "Default printer" : "Default printer (" + printers[0].text + ")";
	else if (cur == "pdf")
		shown = "Save as PDF";
	else
		for (auto &p : printers)
			if (p.name == cur)
				shown = p.text;
	label("Print on");
	ImGui::SetNextItemWidth(ui_em() * 20);
	if (ImGui::BeginCombo("##printer", shown.c_str())) {
		if (ImGui::Selectable("Off", cur.empty() || cur == "none"))
			PrefsRemoveItem("printer");
#if defined(HAVE_CUPS) || defined(_WIN32)
		if (ImGui::Selectable(printers.empty() ? "Default printer" : ("Default printer (" + printers[0].text + ")").c_str(), cur == "default"))
			PrefsReplaceString("printer", "default");
		for (auto &p : printers)
			if (ImGui::Selectable((p.text + "##" + p.name).c_str(), cur == p.name))
				PrefsReplaceString("printer", p.name.c_str());
#endif
		if (ImGui::Selectable("Save as PDF", cur == "pdf"))
			PrefsReplaceString("printer", "pdf");
		ImGui::EndCombo();
	}
	if (pref_string("printer") == "pdf")
		pref_path("Folder", "printdir", true);
	if (!cur.empty() && cur != "none") {
		label("");
		ImGui::PushTextWrapPos(0);
		ImGui::TextDisabled("On the Mac, put \"Host Printer\" from Host Printer.img in the Extensions folder, then choose it in the Chooser.");
		ImGui::PopTextWrapPos();
	}
}

static void network_pane(void)
{
	serial_port("Modem Port", "seriala", 0);
	serial_port("Printer Port", "serialb", 1);
	host_printer();

	section("Network", {"ether"});
	pref_checkbox("Disable networking", "nonet");
	ImGui::BeginDisabled(PrefsFindBool("nonet"));
	if (known("ether")) {
		static std::vector<NetInterface> ifaces = net_interfaces();
		std::string ether = pref_string("ether");
		std::string guid = pref_string("etherguid");
		int cur = -1;
		for (int i = 0; i < (int)ifaces.size(); i++)
			if (ifaces[i].ether == ether && (ifaces[i].guid.empty() || SDL_strcasecmp(ifaces[i].guid.c_str(), guid.c_str()) == 0))
				cur = i;
		label("Interface");
		ImGui::SetNextItemWidth(ui_em() * 20);
		if (ImGui::BeginCombo("##ether", cur >= 0 ? ifaces[cur].text.c_str() : ether.c_str())) {
			for (int i = 0; i < (int)ifaces.size(); i++)
				if (ImGui::Selectable(ifaces[i].text.c_str(), i == cur)) {
					if (ifaces[i].ether.empty())
						PrefsRemoveItem("ether");
					else
						PrefsReplaceString("ether", ifaces[i].ether.c_str());
					if (!ifaces[i].guid.empty())
						PrefsReplaceString("etherguid", ifaces[i].guid.c_str());
				}
			ImGui::EndCombo();
		}
	}
	std::string ether = pref_string("ether");
#ifdef _WIN32
	if (ether == "tap")
		pref_text("Hardware Address", "etherfakeaddress", ui_em() * 12);
#endif
	if (ether == "router" || PrefsFindBool("routerenabled")) {
		pref_text("FTP Ports", "ftp_port_list", ui_em() * 16);
		pref_text("TCP Ports", "tcp_port", ui_em() * 16);
	}
	if (ether == "slirp") {
		port_forwarding();
		pref_multi_list("Host DNS Domains", "host_domain", "e.g. example.local");
	}

	ImGui::EndDisabled();

	section("UDP Tunnel", {"udptunnel"});
	pref_checkbox("Tunnel network packets over UDP", "udptunnel");
	ImGui::BeginDisabled(!PrefsFindBool("udptunnel"));
	pref_int("UDP Port", "udpport", 1, 65535);
	pref_checkbox("Tunnel AppleTalk only (other packets use the interface above)", "udpappletalkonly");
	ImGui::EndDisabled();
}


/*
 *  "System" pane
 */

static void system_pane(void)
{
	section("Machine");
	static const IntChoice models[] = {
		{5, "Mac IIci (Mac OS 7.x)"}, {14, "Quadra 900 (Mac OS 8.x)"},
	};
	pref_int_combo("Model", "modelid", models, IM_ARRAYSIZE(models));

	if (known("cpu")) {
		static const struct { int cpu; bool fpu; const char *name; } cpus[] = {
			{2, false, "68020"}, {2, true, "68020 with FPU"},
			{3, false, "68030"}, {3, true, "68030 with FPU"},
			{4, true, "68040"},
		};
		int cpu = PrefsFindInt32("cpu");
		bool fpu = PrefsFindBool("fpu");
		const char *cpu_name = "Other";
		for (auto &c : cpus)
			if (c.cpu == cpu && (c.fpu == fpu || cpu == 4))
				cpu_name = c.name;
		label("CPU");
		ImGui::SetNextItemWidth(ui_em() * 16);
		if (ImGui::BeginCombo("##cpu", cpu_name)) {
			for (auto &c : cpus)
				if (ImGui::Selectable(c.name, c.cpu == cpu && (c.fpu == fpu || cpu == 4))) {
					PrefsReplaceInt32("cpu", c.cpu);
					PrefsReplaceBool("fpu", c.fpu);
				}
			ImGui::EndCombo();
		}
	}

	{
#ifdef SHEEPSHAVER
		static const int ram_sizes[] = {16, 32, 64, 128, 256, 512, 1024};
#else
		static const int ram_sizes[] = {2, 4, 8, 16, 32, 64, 128, 256, 512, 1024};
#endif
		int ram_mb = PrefsFindInt32("ramsize") >> 20;
		char cur[16];
		snprintf(cur, sizeof(cur), "%d MB", ram_mb);
		label("Memory");
		ImGui::SetNextItemWidth(ui_em() * 16);
		if (ImGui::BeginCombo("##ram", cur)) {
			for (int s : ram_sizes) {
				char lab[16];
				snprintf(lab, sizeof(lab), "%d MB", s);
				if (ImGui::Selectable(lab, s == ram_mb))
					PrefsReplaceInt32("ramsize", s << 20);
			}
			ImGui::EndCombo();
		}
	}
	pref_path("ROM File", "rom");
	pref_int("CPU Clock", "cpuclock", 0, 10000, "MHz (0 = automatic)");
	pref_checkbox("Run 68k code with the DR emulator from the Mac OS ROM", "jit68k");

	section("Clock", {"yearofs", "dayofs"});
	pref_int("Year Offset", "yearofs", -100, 100, "years");
	pref_int("Day Offset", "dayofs", -3650, 3650, "days");

	section("Behavior");
	pref_checkbox("Sleep when the Mac is idle", "idlewait");
	pref_checkbox("Convert clipboard contents", "noclipconversion", true);
	pref_checkbox("Ignore illegal memory accesses", "ignoresegv");
	pref_checkbox("Ignore illegal instructions", "ignoreillegal");
	pref_int("Slow Down", "delay", 0, 100000, "microseconds per 64K instructions");
	pref_path("PRAM File", "xpram");

}


/*
 *  "USB" pane (SheepShaver): host USB devices to pass through to Mac OS
 *  ("usbuim", "usbdevice" prefs)
 *
 *  Windows: the list comes from winusb-switch.exe (next to SheepShaver.exe),
 *  which also moves the chosen devices to WinUSB, the driver libusb needs,
 *  when SheepShaver is started, and back on request; it runs elevated for
 *  that. macOS: the list comes from ioreg (usb_list_macosx.mm); SheepShaver
 *  itself takes the devices when it runs as root.
 */

#ifdef SHEEPSHAVER

struct UsbRow {
	std::string id;			// VVVV:PPPP
	std::string name;
	std::string state;		// its host driver, or why it can't be passed through
	bool can;				// can be passed through
	bool present;			// plugged in
	bool winusb;			// Windows: on WinUSB now
	bool ours;				// Windows: put on WinUSB by winusb-switch
};

static std::vector<UsbRow> usb_rows;
static bool usb_loaded = false;
static int usb_selected = -1;

static bool usb_pref_has(const std::string &id)
{
	const char *str;
	for (int i = 0; (str = PrefsFindString("usbdevice", i)) != NULL; i++)
		if (SDL_strcasecmp(str, id.c_str()) == 0)
			return true;
	return false;
}

static void usb_set_pref(const std::string &id, bool pass)
{
	const char *str;
	for (int i = 0; (str = PrefsFindString("usbdevice", i)) != NULL; )
		if (SDL_strcasecmp(str, id.c_str()) == 0)
			PrefsRemoveItem("usbdevice", i);
		else
			i++;
	if (pass)
		PrefsAddString("usbdevice", id.c_str());
}

#ifdef _WIN32
static std::string usb_helper_path(void)
{
	std::string s = program_dir() + "\\winusb-switch.exe";
	return GetFileAttributesA(s.c_str()) == INVALID_FILE_ATTRIBUTES ? "" : s;
}

// Value of "key" in one line of winusb-switch's JSON output
static std::string json_value(const std::string &line, const char *key)
{
	std::string k = std::string("\"") + key + "\":";
	size_t p = line.find(k);
	if (p == std::string::npos)
		return "";
	p += k.size();
	std::string v;
	if (p < line.size() && line[p] == '"') {
		for (p++; p < line.size() && line[p] != '"'; p++) {
			if (line[p] == '\\' && p + 1 < line.size())
				p++;
			v += line[p];
		}
	} else {
		while (p < line.size() && line[p] != ',' && line[p] != '}')
			v += line[p++];
	}
	return v;
}

// Run the helper without a window and collect its output lines
static bool usb_run_list(std::vector<std::string> &lines)
{
	std::string helper = usb_helper_path();
	if (helper.empty())
		return false;
	SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
	HANDLE rd, wr;
	if (!CreatePipe(&rd, &wr, &sa, 0))
		return false;
	SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
	STARTUPINFOA si;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdOutput = wr;
	si.hStdError = wr;
	PROCESS_INFORMATION pi;
	std::string cmd = "\"" + helper + "\" list";
	BOOL ok = CreateProcessA(NULL, &cmd[0], NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
	CloseHandle(wr);
	if (!ok) {
		CloseHandle(rd);
		return false;
	}
	std::string out;
	char buf[4096];
	DWORD got;
	while (ReadFile(rd, buf, sizeof(buf), &got, NULL) && got)
		out.append(buf, got);
	CloseHandle(rd);
	WaitForSingleObject(pi.hProcess, 10000);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	size_t start = 0, end;
	while ((end = out.find('\n', start)) != std::string::npos) {
		lines.push_back(out.substr(start, end - start));
		start = end + 1;
	}
	return true;
}

// Run winusb-switch elevated (one administrator prompt) with the given
// commands, e.g. "bind 26bd:9917", and wait for it
static void usb_run_elevated(const std::vector<std::string> &cmds)
{
	std::string helper = usb_helper_path();
	if (helper.empty() || cmds.empty())
		return;
	std::string params = "/s /c \"";
	for (size_t i = 0; i < cmds.size(); i++)
		params += (i ? " & \"" : "\"") + helper + "\" " + cmds[i];
	params += "\"";
	SHELLEXECUTEINFOA sei;
	ZeroMemory(&sei, sizeof(sei));
	sei.cbSize = sizeof(sei);
	sei.fMask = SEE_MASK_NOCLOSEPROCESS;
	sei.lpVerb = "runas";
	sei.lpFile = "cmd.exe";
	sei.lpParameters = params.c_str();
	sei.nShow = SW_HIDE;
	if (ShellExecuteExA(&sei) && sei.hProcess) {
		WaitForSingleObject(sei.hProcess, 120000);
		CloseHandle(sei.hProcess);
	}
}
#endif

// The host's USB devices, plus chosen devices that are not plugged in
static void usb_refresh(void)
{
	usb_rows.clear();
	usb_selected = -1;
	pass_drive_list(true);
#if defined(_WIN32)
	std::vector<std::string> lines;
	usb_run_list(lines);
	for (auto &line : lines) {
		std::string id = json_value(line, "id");
		std::string refuse = json_value(line, "refuse");
		if (id.empty() || refuse == "hub")
			continue;
		bool dup = false;
		for (auto &r : usb_rows)
			dup |= r.id == id;
		if (dup)
			continue;
		UsbRow r;
		r.id = id;
		r.name = json_value(line, "product");
		if (r.name.empty())
			r.name = json_value(line, "description");
		r.winusb = json_value(line, "winusb") == "true";
		r.ours = json_value(line, "provider") == "winusb-switch";
		r.can = r.winusb || refuse.empty() || refuse == "in use";
		r.state = r.winusb ? "WinUSB (ready)" : json_value(line, "service");
		if (!refuse.empty() && !r.winusb)
			r.state += " (" + refuse + ")";
		r.present = true;
		usb_rows.push_back(r);
	}
#elif defined(__APPLE__)
	for (auto &d : usb_host_devices())
		usb_rows.push_back({d.id, d.name.empty() ? "(no name)" : d.name, d.reason, d.reason.empty(), true, false, false});
#endif
	const char *str;
	for (int i = 0; (str = PrefsFindString("usbdevice", i)) != NULL; i++) {
		bool listed = false;
		for (auto &r : usb_rows)
			listed |= SDL_strcasecmp(r.id.c_str(), str) == 0;
		if (!listed)
			usb_rows.push_back({str, "(not plugged in)", "", true, false, false, false});
	}
	usb_loaded = true;
}

#ifdef _WIN32
// Start: move the ticked devices that are not on WinUSB yet to WinUSB, and
// report the ones Windows keeps (e.g. a USB disk still in use)
static void usb_bind_on_start(void)
{
	if (!known("usbuim") || !PrefsFindBool("usbuim"))
		return;
	if (!usb_loaded)
		usb_refresh();
	std::vector<std::string> cmds;
	for (auto &r : usb_rows)
		if (usb_pref_has(r.id) && r.present && !r.winusb)
			cmds.push_back("bind " + r.id);
	if (cmds.empty())
		return;
	usb_run_elevated(cmds);
	std::vector<std::string> lines;
	usb_run_list(lines);
	std::string failed;
	for (auto &c : cmds) {
		std::string id = c.substr(5), why = "not changed";
		for (auto &line : lines) {
			if (json_value(line, "id") != id)
				continue;
			if (json_value(line, "winusb") == "true") {
				why.clear();
				break;
			}
			std::string r = json_value(line, "refuse");
			why = r.empty() ? "still on " + json_value(line, "service") : r;
		}
		if (!why.empty())
			failed += "\n" + id + ": " + why;
	}
	if (!failed.empty()) {
		std::string msg = "These USB devices could not be moved to WinUSB and will not be passed through:\n"
			+ failed + "\n\nA USB disk must be ejected in Windows first.";
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, PROGRAM_NAME, msg.c_str(), window);
	}
}
#endif

static void usb_pane(void)
{
	if (!usb_loaded)
		usb_refresh();
	section("USB Passthrough");
	pref_checkbox("Pass USB devices through to Mac OS (experimental)", "usbuim");
	ImGui::PushTextWrapPos(0);
#if defined(_WIN32)
	if (usb_helper_path().empty())
		ImGui::TextDisabled("winusb-switch.exe was not found next to this program, so no devices are listed.");
	else
		ImGui::TextDisabled("Needs USB 1.4 or later in Mac OS. Ticked devices are moved to the WinUSB driver when SheepShaver starts "
			"(Windows asks for permission); \"Give back to Windows\" returns the selected one.");
#else
	ImGui::TextDisabled("Needs USB 1.4 or later in Mac OS. Ticked devices are taken from macOS while SheepShaver runs "
		"(it asks for an administrator password) and given back when it quits. Keyboards, mice, mounted disks "
		"and HID-only devices can't be passed through.");
#endif
	ImGui::PopTextWrapPos();

	ImGui::BeginDisabled(!PrefsFindBool("usbuim"));
	const float buttons_h = ImGui::GetFrameHeightWithSpacing();
	ImGuiTableFlags flags = ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY;
	if (ImGui::BeginTable("usb", 4, flags, ImVec2(0, ImGui::GetContentRegionAvail().y - buttons_h))) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("Device", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
		for (int c = 0; c < 4; c++) {
			ImGui::TableSetColumnIndex(c);
			const char *name = ImGui::TableGetColumnName(c);
			if (c == 0)
				center_in_cell(ImGui::CalcTextSize(name).x);
			ImGui::TableHeader(name);
		}
		for (int i = 0; i < (int)usb_rows.size(); i++) {
			UsbRow &r = usb_rows[i];
			ImGui::PushID(i);
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImVec2 pos = ImGui::GetCursorPos();
			if (list_row("##row", usb_selected == i))
				usb_selected = i;
			ImGui::SetCursorPos(pos);
			// A host CD/DVD drive on the SCSI bus (Volumes) can't be passed through here too
			bool on_scsi = usb_id_on_scsi(r.id);
			bool can = r.can && !on_scsi;
			ImGui::BeginDisabled(!can);
			bool pass = can && usb_pref_has(r.id);
			if (cell_checkbox("##pass", &pass))
				usb_set_pref(r.id, pass);
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(r.name.c_str());
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(r.id.c_str());
			ImGui::TableNextColumn();
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(on_scsi ? "on the SCSI bus (Volumes)" : r.state.c_str());
			ImGui::EndDisabled();
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
#ifdef _WIN32
	static const char *buttons[] = {"Refresh", "Give back to Windows"};
	bool ours = usb_selected >= 0 && usb_selected < (int)usb_rows.size() && usb_rows[usb_selected].ours;
	switch (button_row(buttons, 2, ours ? -1 : 1)) {
		case 0:
			usb_refresh();
			break;
		case 1: {
			std::string id = usb_rows[usb_selected].id;
			usb_set_pref(id, false);
			usb_run_elevated(std::vector<std::string>(1, "unbind " + id));
			usb_refresh();
			break;
		}
	}
#else
	static const char *buttons[] = {"Refresh"};
	if (button_row(buttons, 1) == 0)
		usb_refresh();
#endif
	ImGui::EndDisabled();
}

#endif // SHEEPSHAVER


/*
 *  "JIT Compiler" pane (x86 only)
 */

#ifdef HAVE_JIT_PANE
static void jit_pane(void)
{
	section("Compiler");
	pref_checkbox("Enable JIT compiler", "jit");
	ImGui::BeginDisabled(!PrefsFindBool("jit"));
	pref_checkbox("Translate FPU instructions too", "jitfpu");
	static const IntChoice cache_sizes[] = {
		{1024, "1 MB"}, {2048, "2 MB"}, {4096, "4 MB"}, {8192, "8 MB"}, {16384, "16 MB"},
	};
	pref_int_combo("Cache Size", "jitcachesize", cache_sizes, IM_ARRAYSIZE(cache_sizes), ui_em() * 10);
	pref_checkbox("Lazy cache invalidation", "jitlazyflush");
	pref_checkbox("Follow constant jumps", "jitinline");
	ImGui::EndDisabled();
}
#endif


/*
 *  Dialog results and dropped files
 */

static void handle_dialog_results(void)
{
	std::vector<DialogResult> results;
	{
		std::lock_guard<std::mutex> lock(dialog_mutex);
		results.swap(dialog_results);
	}
	for (auto &r : results) {
		switch (r.kind) {
			case DLG_ADD_VOLUME:
				add_volume(r.path, guess_cdrom(r.path));
				break;
			case DLG_CREATE_VOLUME:
				if (create_volume(r.path, create_size_mb))
					add_volume(r.path, false);
				else
					SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, PROGRAM_NAME, ("Cannot create " + r.path).c_str(), window);
				break;
			case DLG_ADD_FLOPPY:
				add_floppy(r.path);
				break;
			case DLG_PREF_FILE:
			case DLG_PREF_FOLDER:
				PrefsReplaceString(r.pref.c_str(), r.path.c_str());
				break;
		}
	}
}


/*
 *  Main window
 */

// font_size: the size the font was loaded at, for the frame padding that
// gives every control the same height as with UI_EM
static void apply_style(float scale, float font_size)
{
	ImGuiStyle &style = ImGui::GetStyle();
	style = ImGuiStyle();
	ImGui::StyleColorsLight();
	style.WindowRounding = 0;
	style.FrameRounding = 4;
	style.GrabRounding = 4;
	style.FrameBorderSize = 1;
	style.TabRounding = 4;
	style.FramePadding = ImVec2(8, 4);
	style.ItemSpacing = ImVec2(8, 8);
	style.WindowPadding = ImVec2(12, 12);
	style.SeparatorTextBorderSize = 1;
	style.SeparatorTextPadding = ImVec2(0, 2);
	style.ScaleAllSizes(scale);
	style.FontScaleDpi = scale;
	// After ScaleAllSizes(), which rounds down to whole pixels
	const float extra = (UI_EM - font_size) * 0.5f * scale;
	style.FramePadding.y += extra;
	style.SeparatorTextPadding.y += extra;
}

// A system UI font, else ImGui's built-in one; returns the size it was
// loaded at. ImGui sizes a font by its ascent + descent, which Segoe UI makes
// large (1.33 em) and Arial/DejaVu Sans smaller (1.12/1.16 em): their size
// is chosen so the letters come out as big as Segoe UI's at UI_EM.
static float load_font(void)
{
	ImGuiIO &io = ImGui::GetIO();
	static const struct { const char *path; float height_em; } fonts[] = {
#if defined(_WIN32)
		{"C:\\Windows\\Fonts\\segoeui.ttf", 1.3301f},
#elif defined(__APPLE__)
		{"/System/Library/Fonts/Supplemental/Arial.ttf", 1.1172f},
		{"/Library/Fonts/Arial.ttf", 1.1172f},
#else
		{"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 1.1641f},
		{"/usr/share/fonts/TTF/DejaVuSans.ttf", 1.1641f},
		{"/usr/share/fonts/dejavu/DejaVuSans.ttf", 1.1641f},
#endif
	};
	const float segoe_height_em = 1.3301f;
	for (auto &f : fonts) {
		struct stat st;
		// (whole pixels: ImGui rounds font sizes)
		float size = floorf(UI_EM * f.height_em / segoe_height_em + 0.5f);
		if (stat(f.path, &st) == 0 && io.Fonts->AddFontFromFileTTF(f.path, size))
			return size;
	}
	io.Fonts->AddFontDefault();
	return 13.0f;
}

enum EditorResult { ED_QUIT, ED_START };

static std::string config_path;		// --config FILE, passed on to the emulator

// Folder of this program; for a macOS app bundle the folder the bundle is in
static std::string program_dir(void)
{
#if defined(_WIN32)
	char path[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, path, sizeof(path));
	std::string p(path, n);
#elif defined(__APPLE__)
	char buf[4096];
	uint32_t size = sizeof(buf);
	if (_NSGetExecutablePath(buf, &size) != 0)
		return ".";
	char real[PATH_MAX];
	std::string p = realpath(buf, real) ? real : buf;
	size_t app = p.rfind(".app/Contents/MacOS/");
	if (app != std::string::npos)
		p = p.substr(0, app + 4);		// .../Name.app, its folder below
#else
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	std::string p = n > 0 ? std::string(buf, n) : "./x";
#endif
	size_t slash = p.find_last_of("/\\");
	return slash == std::string::npos ? "." : p.substr(0, slash);
}

static bool file_exists(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

// "Start": run the emulator from the same folder, with the same prefs file
static bool launch_emulator(std::string &error)
{
	std::string dir = program_dir();
#if defined(_WIN32)
	std::string exe = dir + "\\" EMULATOR_FILE ".exe";
	if (!file_exists(exe)) {
		error = EMULATOR_FILE ".exe was not found in " + dir + ".";
		return false;
	}
	// The emulator reads BasiliskII_prefs from the current folder, like the
	// editor, so it inherits the current folder
	std::string cmd = "\"" + exe + "\"";
	if (!config_path.empty())
		cmd += " --config \"" + config_path + "\"";
	STARTUPINFOA si = {sizeof(si)};
	PROCESS_INFORMATION pi;
	if (!CreateProcessA(NULL, &cmd[0], NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
		error = EMULATOR_FILE ".exe could not be started.";
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
#else
	std::vector<std::string> args;
#ifdef __APPLE__
	std::string app = dir + "/" EMULATOR_FILE ".app";
	if (!file_exists(app)) {
		error = EMULATOR_FILE ".app was not found in " + dir + ".";
		return false;
	}
	args = {"/usr/bin/open", "-n", app};
	if (!config_path.empty()) {
		args.push_back("--args");
		args.push_back("--config");
		args.push_back(config_path);
	}
#else
	std::string exe = dir + "/" EMULATOR_FILE;
	args.push_back(file_exists(exe) ? exe : "BasiliskII");
	if (!config_path.empty()) {
		args.push_back("--config");
		args.push_back(config_path);
	}
#endif
	std::vector<char *> argv;
	for (auto &a : args)
		argv.push_back(&a[0]);
	argv.push_back(NULL);
	pid_t pid;
	if (posix_spawnp(&pid, argv[0], NULL, NULL, argv.data(), environ) != 0) {
		error = std::string(EMULATOR_FILE " could not be started.");
		return false;
	}
	return true;
#endif
}

static void save_all(void)
{
	store_volumes();
	SavePrefs();
}

static EditorResult run_editor(void)
{
	float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
	if (scale <= 0)
		scale = 1;
	window = SDL_CreateWindow(PROGRAM_NAME " Settings", int(780 * scale), int(640 * scale),
		SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
	if (window == NULL) {
		fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
		return ED_QUIT;
	}
	SDL_Renderer *renderer = SDL_CreateRenderer(window, NULL);
	SDL_SetRenderVSync(renderer, 1);
	SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
	SDL_ShowWindow(window);

	ImGui::CreateContext();
	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = NULL;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	ui_scale = scale;
	float font_size = load_font();
	apply_style(scale, font_size);
	ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
	ImGui_ImplSDLRenderer3_Init(renderer);

	load_volumes();

	EditorResult result = ED_QUIT;
	bool done = false;
	while (!done) {
		SDL_Event event;
		// Idle without events: no need to redraw 60 times a second
		if (SDL_WaitEventTimeout(&event, 250)) {
			do {
				ImGui_ImplSDL3_ProcessEvent(&event);
				switch (event.type) {
					case SDL_EVENT_QUIT:
					case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
						done = true;
						break;
					case SDL_EVENT_DROP_FILE:
						add_volume(event.drop.data, guess_cdrom(event.drop.data));
						break;
				}
			} while (SDL_PollEvent(&event));
		}
		handle_dialog_results();

		ImGui_ImplSDLRenderer3_NewFrame();
		ImGui_ImplSDL3_NewFrame();
		ImGui::NewFrame();

		const ImGuiViewport *vp = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(vp->WorkPos);
		ImGui::SetNextWindowSize(vp->WorkSize);
		ImGui::Begin("main", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

		const float bottom_h = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
		if (ImGui::BeginTabBar("tabs")) {
			static const struct { const char *title; void (*draw)(void); } panes[] = {
				{"Volumes", volumes_pane},
				{"Floppy Disks", floppy_pane},
				{"Display & Sound", display_pane},
				{"Keyboard & Mouse", input_pane},
				{"Serial & Network", network_pane},
				{"System", system_pane},
#ifdef SHEEPSHAVER
				{"USB", usb_pane},
#endif
#ifdef HAVE_JIT_PANE
				{"JIT Compiler", jit_pane},
#endif
			};
			for (auto &p : panes)
				if (ImGui::BeginTabItem(p.title)) {
					// Each pane scrolls on its own if it is taller than the window
					ImGui::BeginChild("pane", ImVec2(0, -bottom_h));
					p.draw();
					ImGui::EndChild();
					ImGui::EndTabItem();
				}
			ImGui::EndTabBar();
		}

		ImGui::Separator();
		static const char *main_buttons[] = {"Start", "Save", "Quit"};
		switch (button_row(main_buttons, 3)) {
			case 0: {
				save_all();
#if defined(SHEEPSHAVER) && defined(_WIN32)
				usb_bind_on_start();
#endif
				std::string error;
				if (launch_emulator(error)) {
					result = ED_START;
					done = true;
				} else
					SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, PROGRAM_NAME, error.c_str(), window);
				break;
			}
			case 1:
				save_all();
				break;
			case 2:
				done = true;
				break;
		}
		ImGui::End();

		ImGui::Render();
		SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
		SDL_SetRenderDrawColor(renderer, 240, 240, 240, 255);
		SDL_RenderClear(renderer);
		ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
		SDL_RenderPresent(renderer);
	}

	ImGui_ImplSDLRenderer3_Shutdown();
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	window = NULL;
	return result;
}


/*
 *  Standalone prototype: BasiliskIIPrefs [--config FILE]
 */

// Error alert for the shared prefs/platform code
void ErrorAlert(const char *text)
{
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, PROGRAM_NAME, text, window);
}

#ifdef SHEEPSHAVER
// Called by PrefsInit()/PrefsExit() in SheepShaver (dummy/prefs_dummy.cpp in the emulator)
void prefs_init(void) {}
void prefs_exit(void) {}
#endif

// Serial port defaults (in the emulator from sys_*.cpp, which the editor
// doesn't link); the emulator adds its own if the prefs have none
void SysAddSerialPrefs(void)
{
#ifdef _WIN32
	PrefsAddString("seriala", "COM1");
	PrefsAddString("serialb", "COM2");
#endif
}

#ifdef _WIN32
typedef std::basic_string<TCHAR> tstring;
extern tstring UserPrefsPath;		// prefs_windows.cpp
#else
extern std::string UserPrefsPath;	// prefs_unix.cpp
#endif

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
			config_path = argv[++i];
#ifdef _WIN32
			UserPrefsPath = to_tstring(config_path.c_str());
#else
			UserPrefsPath = config_path;
#endif
		}

	if (!SDL_Init(SDL_INIT_VIDEO)) {
		fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
		return 1;
	}
	AddPrefsDefaults();
	AddPlatformPrefsDefaults();
	LoadPrefs(NULL);

	// The emulator may run in another folder: pass it the full path
	if (!config_path.empty()) {
#ifdef _WIN32
		char full[MAX_PATH];
		if (GetFullPathNameA(config_path.c_str(), sizeof(full), full, NULL))
			config_path = full;
#else
		char full[PATH_MAX];
		if (realpath(config_path.c_str(), full))
			config_path = full;
#endif
	}

	EditorResult r = run_editor();
	printf("%s\n", r == ED_START ? "start" : "quit");

	PrefsExit();
	SDL_Quit();
	return r == ED_START ? 0 : 1;
}
