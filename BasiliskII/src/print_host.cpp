/*
 *  print_host.cpp - Host printer for the "Host Printer" Chooser driver
 *
 *  The Mac side is classicvirtio's "Host Printer" (and "Host Printer GX")
 *  printer driver. It renders each page into 32-bit pixels and hands them,
 *  a band at a time, to a driver named ".VirtioPrint" with one Control call
 *  (csCode 128, csParam = struct PrintCall *). On QEMU that driver forwards
 *  the call to a virtio device; here the emulator's own .VirtioPrint driver
 *  (rom_patches.cpp) lands in PrintHostControl().
 *
 *  The pages are compressed straight into a PDF, one image per page, which
 *  at the end of the job goes to a host printer or is left in a folder.
 *  CUPS prints the PDF; on Windows the page images are drawn on the printer
 *  through GDI. Ported from QEMU's hw/virtio/virtio-print.c (same author).
 *
 *  Prefs: "printer" = none (no driver), default, pdf (save to "printdir")
 *  or the name of a host printer.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cpu_emulation.h"
#include "macos_util.h"
#include "prefs.h"
#include "print_host.h"

#define DEBUG 0
#include "debug.h"

#ifdef HAVE_ZLIB
#include <zlib.h>

#ifdef HAVE_CUPS
#include <cups/cups.h>
#define HOST_PRINTING
#elif defined(_WIN32)
#include <windows.h>
#include <winspool.h>
#define HOST_PRINTING
#else
#include <unistd.h>
#endif
#ifndef _WIN32
#include <unistd.h>
#endif

// The Mac's struct PrintCall (classicvirtio printcall.h), big-endian
enum {
	pcOp = 0,
	pcA = 4,			// uint32 a[7]
	pcData = 32,		// const void *
	pcDataLen = 36,
	pcStatus = 40,		// out
	pcB = 44,			// out: uint32 b[7]
	pcPayload = 72,		// out: char[256]
	pcSize = 328
};

const int PRINT_CSCODE = 128;
const uint32 PRINT_MAX_DATA = 0x10000;

enum {
	kPrintInfo = 0,		// -> payload: name[64], message[128]
	kPrintMedia = 1,	// a0 index -> payload: name[64]
	kPrintBeginJob = 2,	// a0 copies, data: title (C string)
	kPrintBeginPage = 3,// a0 width px, a1 height px, a2 w, a3 h (1/100 pt)
	kPrintBand = 4,		// a0 rows, a1 bytes per row, data: the rows;
						// a2 x, a3 pixels (0: all), a4 row + 1 (0: next)
	kPrintEndPage = 5,
	kPrintEndJob = 6,	// -> payload: message[128]
	kPrintAbort = 7
};

enum {
	kPrintOK = 0,
	kPrintErr = 1,
	kPrintNoMedia = 2,
	kPrintBadState = 3
};

// printer states, as IPP
enum {
	kPrinterIdle = 3,
	kPrinterBusy = 4,
	kPrinterStopped = 5
};

const uint32 MAX_PIXELS = 20000;
const int MAX_MEDIA = 32;
const int INFO_TTL_SECONDS = 10;

struct Media {
	char name[64];		// Mac Roman
	uint32 size[6];		// width, height, left, top, right, bottom (1/100 pt)
};

// What the Mac is told about the printer, filled in by a thread
struct Info {
	char name[64];
	char message[128];
	uint32 state, color, def;
	uint32 n_media;
	Media media[MAX_MEDIA];
};

// Where a page's image is in the PDF
struct PageImage {
	long start, length;
	uint32 w, h;				// pixels
	uint32 media_w, media_h;	// 1/100 pt
};

static bool enabled = false;
static std::string printer;		// host queue; empty = the default printer
static std::string save_to;		// folder: save PDFs there instead of printing

// Printer info thread (on the heap: a running std::thread must not be
// destroyed at exit, which would end the program)
static std::thread *info_thread;
static std::mutex info_lock;
static std::condition_variable info_cond;
static bool info_valid, info_busy, info_quit, info_want;
static std::chrono::steady_clock::time_point info_when;
static Info info;

// The job in progress
static bool in_job, in_page;
static FILE *pdf;
static std::string path, title;
static uint32 copies;
static std::vector<long> offsets;
static std::vector<uint32> pages;
static std::vector<PageImage> images;
static z_stream *zs;
static std::vector<uint8> rowbuf, zbuf;
static long stream_start;
static uint32 page_w, page_h, media_w, media_h, rows_done;


/*
 *  Mac Roman <-> UTF-8
 */

static const uint16 mac_roman_high[128] = {
	0x00c4, 0x00c5, 0x00c7, 0x00c9, 0x00d1, 0x00d6, 0x00dc, 0x00e1, 0x00e0, 0x00e2, 0x00e4, 0x00e3, 0x00e5, 0x00e7, 0x00e9, 0x00e8,
	0x00ea, 0x00eb, 0x00ed, 0x00ec, 0x00ee, 0x00ef, 0x00f1, 0x00f3, 0x00f2, 0x00f4, 0x00f6, 0x00f5, 0x00fa, 0x00f9, 0x00fb, 0x00fc,
	0x2020, 0x00b0, 0x00a2, 0x00a3, 0x00a7, 0x2022, 0x00b6, 0x00df, 0x00ae, 0x00a9, 0x2122, 0x00b4, 0x00a8, 0x2260, 0x00c6, 0x00d8,
	0x221e, 0x00b1, 0x2264, 0x2265, 0x00a5, 0x00b5, 0x2202, 0x2211, 0x220f, 0x03c0, 0x222b, 0x00aa, 0x00ba, 0x03a9, 0x00e6, 0x00f8,
	0x00bf, 0x00a1, 0x00ac, 0x221a, 0x0192, 0x2248, 0x2206, 0x00ab, 0x00bb, 0x2026, 0x00a0, 0x00c0, 0x00c3, 0x00d5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201c, 0x201d, 0x2018, 0x2019, 0x00f7, 0x25ca, 0x00ff, 0x0178, 0x2044, 0x20ac, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1, 0x00cb, 0x00c8, 0x00cd, 0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4,
	0xf8ff, 0x00d2, 0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc, 0x00af, 0x02d8, 0x02d9, 0x02da, 0x00b8, 0x02dd, 0x02db, 0x02c7
};

// Mac Roman, NUL-terminated, at most size bytes with the NUL
static void to_macroman(char *dst, size_t size, const std::string &utf8)
{
	size_t i = 0, o = 0;
	while (o + 1 < size && i < utf8.size()) {
		uint32 c = (uint8)utf8[i];
		int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
		c &= extra == 3 ? 0x07 : extra == 2 ? 0x0f : extra == 1 ? 0x1f : 0x7f;
		i++;
		for (int k = 0; k < extra && i < utf8.size(); k++, i++)
			c = (c << 6) | ((uint8)utf8[i] & 0x3f);
		char out = '?';
		if (c < 0x80)
			out = (char)c;
		else
			for (int k = 0; k < 128; k++)
				if (mac_roman_high[k] == c) {
					out = (char)(0x80 + k);
					break;
				}
		dst[o++] = out;
	}
	dst[o] = 0;
}

static std::string from_macroman(const char *mr)
{
	std::string s;
	for (; *mr; mr++) {
		uint32 c = (uint8)*mr;
		if (c >= 0x80)
			c = mac_roman_high[c - 0x80];
		if (c < 0x80)
			s += (char)c;
		else if (c < 0x800) {
			s += (char)(0xc0 | (c >> 6));
			s += (char)(0x80 | (c & 0x3f));
		} else {
			s += (char)(0xe0 | (c >> 12));
			s += (char)(0x80 | ((c >> 6) & 0x3f));
			s += (char)(0x80 | (c & 0x3f));
		}
	}
	return s;
}

static std::string strprintf(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return buf;
}

static bool file_exists(const std::string &p)
{
	struct stat st;
	return stat(p.c_str(), &st) == 0;
}

static std::string basename_of(const std::string &p)
{
	size_t n = p.find_last_of("/\\");
	std::string b = n == std::string::npos ? p : p.substr(n + 1);
	if (b.empty() && n != std::string::npos && n > 0)
		return basename_of(p.substr(0, n));
	return b;
}


/*
 *  What the printer is
 */

#ifdef HOST_PRINTING
// 1/100 mm to 1/100 pt
static uint32 hmm_to_hpt(int hmm)
{
	return hmm > 0 ? (uint32)((int64)hmm * 7200 / 2540) : 0;
}
#endif

static void set_media(Media *m, const char *name, uint32 w, uint32 h, uint32 margin)
{
	to_macroman(m->name, sizeof(m->name), name);
	m->size[0] = w;
	m->size[1] = h;
	m->size[2] = m->size[3] = m->size[4] = m->size[5] = margin;
}

// Without a host printer: the common sizes, with quarter-inch margins
static void default_media(Info *pi)
{
	pi->n_media = 0;
	set_media(&pi->media[pi->n_media++], "US Letter", 61200, 79200, 1800);
	set_media(&pi->media[pi->n_media++], "US Legal", 61200, 100800, 1800);
	set_media(&pi->media[pi->n_media++], "A4", 59528, 84189, 1800);
	set_media(&pi->media[pi->n_media++], "A5", 41953, 59528, 1800);
	set_media(&pi->media[pi->n_media++], "B5", 49890, 70866, 1800);
	pi->def = 0;
}

static void no_printer(Info *pi, const std::string &queue)
{
	to_macroman(pi->name, sizeof(pi->name), queue.empty() ? "No host printer" : queue);
	to_macroman(pi->message, sizeof(pi->message), "The host has no such printer");
	pi->state = kPrinterStopped;
	pi->color = 1;
	default_media(pi);
}

#ifdef HAVE_CUPS
// "na_letter_8.5x11in" and the like, for people
static std::string media_name(const char *pwg)
{
	static const char *const known[][2] = {
		{"na_letter_", "US Letter"}, {"na_legal_", "US Legal"},
		{"na_executive_", "Executive"}, {"na_ledger_", "Tabloid"},
		{"na_invoice_", "Statement"}, {"na_govt-letter_", "8 x 10 in"},
		{"na_index-3x5_", "Index card 3 x 5"},
		{"na_index-4x6_", "Index card 4 x 6"},
		{"na_index-5x8_", "Index card 5 x 8"},
		{"na_number-10_", "Envelope #10"}, {"na_monarch_", "Envelope Monarch"},
		{"iso_a3_", "A3"}, {"iso_a4_", "A4"}, {"iso_a5_", "A5"},
		{"iso_a6_", "A6"}, {"iso_b5_", "B5"}, {"jis_b4_", "B4 (JIS)"},
		{"jis_b5_", "B5 (JIS)"}, {"iso_dl_", "Envelope DL"},
		{"iso_c5_", "Envelope C5"}, {"iso_c6_", "Envelope C6"},
		{"om_folio_", "Folio"}, {"oe_photo-l_", "Photo L"},
	};
	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (strncmp(pwg, known[i][0], strlen(known[i][0])) == 0)
			return known[i][1];
	const char *first = strchr(pwg, '_'), *last = strrchr(pwg, '_');
	if (!first || first == last)
		return pwg;

	// the kind of paper, then its size: "Photo 4x6 (4 x 6 in)"
	std::string kind(first + 1, last - first - 1);
	for (auto &c : kind)
		if (c == '-')
			c = ' ';
	if (!kind.empty() && kind[0] >= 'a' && kind[0] <= 'z')
		kind[0] -= 'a' - 'A';
	std::string dims(last + 1);
	size_t x = dims.find('x');
	if (x == std::string::npos)
		return kind;
	size_t unit = x + 1;
	while (unit < dims.size() && ((dims[unit] >= '0' && dims[unit] <= '9') || dims[unit] == '.'))
		unit++;
	return kind + " (" + dims.substr(0, x) + " x " + dims.substr(x + 1, unit - x - 1) + " " + dims.substr(unit) + ")";
}

static void cups_info(Info *pi, const std::string &queue)
{
	cups_dest_t *dest = cupsGetNamedDest(CUPS_HTTP_DEFAULT, queue.empty() ? NULL : queue.c_str(), NULL);
	if (!dest) {
		no_printer(pi, queue);
		return;
	}

	const char *v = cupsGetOption("printer-info", dest->num_options, dest->options);
	to_macroman(pi->name, sizeof(pi->name), v && *v ? v : dest->name);

	v = cupsGetOption("printer-state", dest->num_options, dest->options);
	pi->state = v ? atoi(v) : kPrinterIdle;
	const char *reasons = cupsGetOption("printer-state-reasons", dest->num_options, dest->options);
	v = cupsGetOption("printer-state-message", dest->num_options, dest->options);
	if (v && *v)
		to_macroman(pi->message, sizeof(pi->message), v);
	else if (reasons && *reasons && strcmp(reasons, "none"))
		to_macroman(pi->message, sizeof(pi->message), reasons);
	else
		pi->message[0] = 0;

	pi->n_media = 0;
	pi->def = 0;
	pi->color = 1;
	cups_dinfo_t *dinfo = cupsCopyDestInfo(CUPS_HTTP_DEFAULT, dest);
	if (dinfo) {
		cups_size_t size, def;
		pi->color = cupsCheckDestSupported(CUPS_HTTP_DEFAULT, dest, dinfo, "print-color-mode", "color");
		memset(&def, 0, sizeof(def));
		cupsGetDestMediaDefault(CUPS_HTTP_DEFAULT, dest, dinfo, CUPS_MEDIA_FLAGS_DEFAULT, &def);
		int n = cupsGetDestMediaCount(CUPS_HTTP_DEFAULT, dest, dinfo, CUPS_MEDIA_FLAGS_DEFAULT);
		for (int i = 0; i < n && pi->n_media < MAX_MEDIA; i++) {
			Media *m = &pi->media[pi->n_media];
			if (!cupsGetDestMediaByIndex(CUPS_HTTP_DEFAULT, dest, dinfo, i, CUPS_MEDIA_FLAGS_DEFAULT, &size)
			 || size.width <= 0 || size.length <= 0)
				continue;

			// one entry per paper size: the borderless variants go
			bool dup = false;
			for (uint32 j = 0; j < pi->n_media; j++)
				if (pi->media[j].size[0] == hmm_to_hpt(size.width) && pi->media[j].size[1] == hmm_to_hpt(size.length)) {
					dup = true;
					break;
				}
			if (dup)
				continue;
			const char *ln = cupsLocalizeDestMedia(CUPS_HTTP_DEFAULT, dest, dinfo, CUPS_MEDIA_FLAGS_DEFAULT, &size);
			if (ln && *ln && strcmp(ln, size.media))
				to_macroman(m->name, sizeof(m->name), ln);
			else
				to_macroman(m->name, sizeof(m->name), media_name(size.media));
			m->size[0] = hmm_to_hpt(size.width);
			m->size[1] = hmm_to_hpt(size.length);
			m->size[2] = hmm_to_hpt(size.left);
			m->size[3] = hmm_to_hpt(size.top);
			m->size[4] = hmm_to_hpt(size.right);
			m->size[5] = hmm_to_hpt(size.bottom);
			if (!strcmp(size.media, def.media))
				pi->def = pi->n_media;
			pi->n_media++;
		}
		cupsFreeDestInfo(dinfo);
	}
	if (!pi->n_media)
		default_media(pi);
	cupsFreeDests(1, dest);
}
#endif

#ifdef _WIN32
// 1/10 mm to 1/100 pt
static uint32 tmm_to_hpt(LONG tmm)
{
	return hmm_to_hpt(tmm * 10);
}

static std::wstring to_wide(const std::string &s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
	std::wstring w(n > 0 ? n : 1, 0);
	if (n > 0)
		MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
	w.resize(wcslen(w.c_str()));
	return w;
}

static std::string from_wide(const wchar_t *w)
{
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
	if (n <= 0)
		return "?";
	std::string s(n, 0);
	WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, NULL, NULL);
	s.resize(strlen(s.c_str()));
	return s;
}

// The queue's name, or the default printer's; empty when there is none
static std::wstring win_printer(const std::string &queue)
{
	if (!queue.empty())
		return to_wide(queue);
	DWORD n = 0;
	GetDefaultPrinterW(NULL, &n);
	if (!n)
		return L"";
	std::vector<wchar_t> w(n);
	if (!GetDefaultPrinterW(&w[0], &n))
		return L"";
	return &w[0];
}

// The printer's own settings, which a job starts from
static std::vector<uint8> win_devmode(HANDLE h, const std::wstring &name)
{
	std::vector<uint8> dm;
	LONG n = DocumentPropertiesW(NULL, h, (LPWSTR)name.c_str(), NULL, NULL, 0);
	if (n <= 0)
		return dm;
	dm.resize(n);
	if (DocumentPropertiesW(NULL, h, (LPWSTR)name.c_str(), (DEVMODEW *)&dm[0], NULL, DM_OUT_BUFFER) != IDOK)
		dm.clear();
	return dm;
}

// What the printer cannot reach, from a DC on its default paper
static void win_margins(const std::wstring &name, uint32 margin[4])
{
	margin[0] = margin[1] = margin[2] = margin[3] = 1800;
	HDC dc = CreateDCW(L"WINSPOOL", name.c_str(), NULL, NULL);
	if (!dc)
		return;
	int dx = GetDeviceCaps(dc, LOGPIXELSX), dy = GetDeviceCaps(dc, LOGPIXELSY);
	int ox = GetDeviceCaps(dc, PHYSICALOFFSETX), oy = GetDeviceCaps(dc, PHYSICALOFFSETY);
	if (dx > 0 && dy > 0) {
		int rx = GetDeviceCaps(dc, PHYSICALWIDTH) - ox - GetDeviceCaps(dc, HORZRES);
		int ry = GetDeviceCaps(dc, PHYSICALHEIGHT) - oy - GetDeviceCaps(dc, VERTRES);
		margin[0] = (uint32)((int64)ox * 7200 / dx);
		margin[1] = (uint32)((int64)oy * 7200 / dy);
		margin[2] = (uint32)((int64)(rx > 0 ? rx : 0) * 7200 / dx);
		margin[3] = (uint32)((int64)(ry > 0 ? ry : 0) * 7200 / dy);
	}
	DeleteDC(dc);
}

static void win_info(Info *pi, const std::string &queue)
{
	std::wstring wname = win_printer(queue);
	HANDLE h = NULL;
	if (wname.empty() || !OpenPrinterW((LPWSTR)wname.c_str(), &h, NULL)) {
		no_printer(pi, queue);
		return;
	}
	to_macroman(pi->name, sizeof(pi->name), from_wide(wname.c_str()));
	pi->state = kPrinterIdle;
	pi->message[0] = 0;

	DWORD need = 0;
	GetPrinterW(h, 2, NULL, 0, &need);
	if (need) {
		std::vector<uint8> buf(need);
		PRINTER_INFO_2W *p2 = (PRINTER_INFO_2W *)&buf[0];
		if (GetPrinterW(h, 2, &buf[0], need, &need)) {
			DWORD st = p2->Status;
			const char *why = NULL;
			if (st & PRINTER_STATUS_PAUSED)
				why = "The printer is paused";
			else if (st & PRINTER_STATUS_OFFLINE)
				why = "The printer is offline";
			else if (st & PRINTER_STATUS_PAPER_OUT)
				why = "The printer is out of paper";
			else if (st & PRINTER_STATUS_PAPER_JAM)
				why = "The paper is jammed";
			else if (st & (PRINTER_STATUS_ERROR | PRINTER_STATUS_NOT_AVAILABLE | PRINTER_STATUS_USER_INTERVENTION))
				why = "The printer needs attention";
			if (why) {
				pi->state = kPrinterStopped;
				to_macroman(pi->message, sizeof(pi->message), why);
			} else if (p2->cJobs || (st & PRINTER_STATUS_PRINTING))
				pi->state = kPrinterBusy;
		}
	}
	pi->color = DeviceCapabilitiesW(wname.c_str(), NULL, DC_COLORDEVICE, NULL, NULL) != 0;

	pi->n_media = 0;
	pi->def = 0;
	std::vector<uint8> dmbuf = win_devmode(h, wname);
	DEVMODEW *dm = dmbuf.empty() ? NULL : (DEVMODEW *)&dmbuf[0];
	uint32 margin[4];
	win_margins(wname, margin);
	int n = DeviceCapabilitiesW(wname.c_str(), NULL, DC_PAPERS, NULL, NULL);
	if (n > 0 && n < 1000) {
		std::vector<WORD> ids(n);
		std::vector<POINT> sz(n);
		std::vector<wchar_t> names((size_t)n * 64 + 1);
		if (DeviceCapabilitiesW(wname.c_str(), NULL, DC_PAPERS, (LPWSTR)&ids[0], NULL) == n
		 && DeviceCapabilitiesW(wname.c_str(), NULL, DC_PAPERSIZE, (LPWSTR)&sz[0], NULL) == n
		 && DeviceCapabilitiesW(wname.c_str(), NULL, DC_PAPERNAMES, &names[0], NULL) == n) {
			for (int i = 0; i < n && pi->n_media < MAX_MEDIA; i++) {
				Media *m = &pi->media[pi->n_media];
				if (sz[i].x <= 0 || sz[i].y <= 0)
					continue;
				bool dup = false;
				for (uint32 j = 0; j < pi->n_media; j++)
					if (pi->media[j].size[0] == tmm_to_hpt(sz[i].x) && pi->media[j].size[1] == tmm_to_hpt(sz[i].y)) {
						dup = true;
						break;
					}
				if (dup)
					continue;
				wchar_t nm[65];
				memcpy(nm, &names[(size_t)i * 64], 64 * sizeof(wchar_t));
				nm[64] = 0;
				to_macroman(m->name, sizeof(m->name), from_wide(nm));
				m->size[0] = tmm_to_hpt(sz[i].x);
				m->size[1] = tmm_to_hpt(sz[i].y);
				memcpy(&m->size[2], margin, sizeof(margin));
				if (dm && (dm->dmFields & DM_PAPERSIZE) && dm->dmPaperSize == ids[i])
					pi->def = pi->n_media;
				pi->n_media++;
			}
		}
	}
	if (!pi->n_media)
		default_media(pi);
	ClosePrinter(h);
}
#endif

static void info_thread_func(void)
{
	std::unique_lock<std::mutex> lock(info_lock);
	while (!info_quit) {
		if (!info_want) {
			info_cond.wait(lock);
			continue;
		}
		info_want = false;
		info_busy = true;
		lock.unlock();

		Info fresh;
		memset(&fresh, 0, sizeof(fresh));
		if (!save_to.empty()) {
			to_macroman(fresh.name, sizeof(fresh.name), "Save as PDF in " + basename_of(save_to));
			fresh.state = kPrinterIdle;
			fresh.color = 1;
			default_media(&fresh);
		} else {
#ifdef HAVE_CUPS
			cups_info(&fresh, printer);
#elif defined(_WIN32)
			win_info(&fresh, printer);
#else
			to_macroman(fresh.name, sizeof(fresh.name), "No host printing");
			to_macroman(fresh.message, sizeof(fresh.message), "This host can only save PDFs");
			fresh.state = kPrinterStopped;
			fresh.color = 1;
			default_media(&fresh);
#endif
		}

		lock.lock();
		info = fresh;
		info_valid = true;
		info_busy = false;
		info_when = std::chrono::steady_clock::now();
		info_cond.notify_all();
	}
}

// A copy of the latest info; the first call waits for it a little
static void get_info(Info *out)
{
	std::unique_lock<std::mutex> lock(info_lock);
	auto now = std::chrono::steady_clock::now();
	if (!info_busy && (!info_valid || now - info_when > std::chrono::seconds(INFO_TTL_SECONDS))) {
		info_want = true;
		info_cond.notify_all();
	}
	auto deadline = now + std::chrono::seconds(3);
	while (!info_valid && std::chrono::steady_clock::now() < deadline)
		info_cond.wait_for(lock, std::chrono::milliseconds(200));
	if (info_valid)
		*out = info;
	else {
		memset(out, 0, sizeof(*out));
		to_macroman(out->name, sizeof(out->name), "Host printer");
		to_macroman(out->message, sizeof(out->message), "The host printer does not answer");
		out->state = kPrinterBusy;
		out->color = 1;
		default_media(out);
	}
}


/*
 *  PDF writing
 */

static uint32 pdf_new_obj(void)
{
	offsets.push_back(0);
	return offsets.size() - 1;
}

static void pdf_begin_obj(uint32 n)
{
	offsets[n] = ftell(pdf);
	fprintf(pdf, "%u 0 obj\n", n);
}

static void pdf_pt(FILE *f, uint32 hpt)
{
	fprintf(f, "%u.%02u", hpt / 100, hpt % 100);
}

static void job_discard(void)
{
	if (zs) {
		deflateEnd(zs);
		delete zs;
		zs = NULL;
	}
	if (pdf) {
		fclose(pdf);
		pdf = NULL;
	}
	if (!path.empty()) {
		remove(path.c_str());
		path.clear();
	}
	offsets.clear();
	pages.clear();
	images.clear();
	title.clear();
	rowbuf.clear();
	zbuf.clear();
	in_job = in_page = false;
}

static bool zwrite(int flush)
{
	do {
		zs->next_out = &zbuf[0];
		zs->avail_out = zbuf.size();
		if (deflate(zs, flush) == Z_STREAM_ERROR)
			return false;
		fwrite(&zbuf[0], 1, zbuf.size() - zs->avail_out, pdf);
	} while (zs->avail_out == 0);
	return true;
}

// n rows of 32-bit ARGB pixels (NULL: white rows)
static bool page_rows(const uint8 *argb, uint32 n)
{
	for (uint32 r = 0; r < n && rows_done < page_h; r++, rows_done++) {
		uint8 *q = &rowbuf[0];
		if (argb) {
			const uint8 *p = argb + (size_t)r * page_w * 4;
			for (uint32 x = 0; x < page_w; x++, p += 4) {
				*q++ = p[1];
				*q++ = p[2];
				*q++ = p[3];
			}
		} else
			memset(q, 0xff, page_w * 3);
		zs->next_in = &rowbuf[0];
		zs->avail_in = page_w * 3;
		if (!zwrite(Z_NO_FLUSH))
			return false;
	}
	return true;
}

static FILE *open_temp(std::string &p)
{
#ifdef _WIN32
	char dir[MAX_PATH], name[MAX_PATH];
	if (!GetTempPathA(sizeof(dir), dir) || !GetTempFileNameA(dir, "b2p", 0, name))
		return NULL;
	p = name;
	return fopen(name, "wb");
#else
	const char *tmp = getenv("TMPDIR");
	std::string t = std::string(tmp && *tmp ? tmp : "/tmp") + "/macemu-print-XXXXXX.pdf";
	std::vector<char> buf(t.begin(), t.end());
	buf.push_back(0);
	int fd = mkstemps(&buf[0], 4);
	if (fd < 0)
		return NULL;
	p = &buf[0];
	return fdopen(fd, "wb");
#endif
}

static uint32 do_begin_job(uint32 n_copies, const char *title_mr)
{
	job_discard();
	copies = n_copies ? (n_copies < 999 ? n_copies : 999) : 1;
	title = from_macroman(title_mr);

	if (!save_to.empty()) {
		std::string base = title;
		for (auto &c : base)
			if (c == '/' || c == ':' || c == '\\' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				c = '-';
		if (base.empty())
			base = "Untitled";
		path = save_to + "/" + base + ".pdf";
		for (int i = 2; file_exists(path) && i < 1000; i++)
			path = save_to + "/" + base + strprintf(" %d.pdf", i);
		pdf = fopen(path.c_str(), "wb");
	} else
		pdf = open_temp(path);
	if (!pdf) {
		fprintf(stderr, "Host printer: cannot write %s\n", path.c_str());
		path.clear();
		return kPrintErr;
	}

	offsets.push_back(0);	// object 0
	pdf_new_obj();			// 1: catalog
	pdf_new_obj();			// 2: page tree
	fputs("%PDF-1.4\n%\xe2\xe3\xcf\xd3\n", pdf);
	in_job = true;
	return kPrintOK;
}

static uint32 do_begin_page(const uint32 *a)
{
	if (!in_job || in_page)
		return kPrintBadState;
	if (!a[0] || !a[1] || a[0] > MAX_PIXELS || a[1] > MAX_PIXELS || !a[2] || !a[3])
		return kPrintErr;
	page_w = a[0];
	page_h = a[1];
	media_w = a[2];
	media_h = a[3];
	rows_done = 0;

	uint32 img = pdf_new_obj(), len = pdf_new_obj();
	pdf_begin_obj(img);
	fprintf(pdf, "<< /Type /XObject /Subtype /Image /Width %u /Height %u"
		" /ColorSpace /DeviceRGB /BitsPerComponent 8"
		" /Filter /FlateDecode /Length %u 0 R >>\nstream\n", page_w, page_h, len);
	stream_start = ftell(pdf);

	zs = new z_stream;
	memset(zs, 0, sizeof(*zs));
	if (deflateInit(zs, 6) != Z_OK) {
		delete zs;
		zs = NULL;
		return kPrintErr;
	}
	rowbuf.resize((size_t)page_w * 3);
	zbuf.resize(65536);
	in_page = true;
	return kPrintOK;
}

// Rows of pixels: a0 of them, a1 bytes apart. Optionally only part of each
// row (a3 pixels from a2 across, the rest white) and from a row further
// down (a4 - 1; the rows skipped are white).
static uint32 do_band(const uint32 *a, const uint8 *data, uint32 len)
{
	uint32 rows = a[0], stride = a[1], x = a[2], n = a[3] ? a[3] : page_w;
	if (!in_page)
		return kPrintBadState;
	if (rows > MAX_PIXELS || x > page_w || n > MAX_PIXELS || stride < (uint64)n * 4)
		return kPrintErr;
	if (a[4] && a[4] - 1 > rows_done && !page_rows(NULL, a[4] - 1 - rows_done))
		return kPrintErr;
	if (n > page_w - x)
		n = page_w - x;
	std::vector<uint8> row((size_t)page_w * 4);
	for (uint32 r = 0; r < rows; r++) {
		uint64 off = (uint64)r * stride;
		if (off + (uint64)n * 4 > len)
			return kPrintErr;
		memset(&row[0], 0xff, row.size());
		memcpy(&row[(size_t)x * 4], data + off, (size_t)n * 4);
		if (!page_rows(&row[0], 1))
			return kPrintErr;
	}
	return kPrintOK;
}

static uint32 do_end_page(void)
{
	if (!in_page)
		return kPrintBadState;

	// rows the Mac never sent are white
	if (!page_rows(NULL, page_h - rows_done) || !zwrite(Z_FINISH))
		return kPrintErr;
	deflateEnd(zs);
	delete zs;
	zs = NULL;
	rowbuf.clear();
	zbuf.clear();

	long length = ftell(pdf) - stream_start;
	PageImage im = {stream_start, length, page_w, page_h, media_w, media_h};
	images.push_back(im);
	fputs("\nendstream\nendobj\n", pdf);
	uint32 len_obj = offsets.size() - 1;
	pdf_begin_obj(len_obj);
	fprintf(pdf, "%ld\nendobj\n", length);

	uint32 content = pdf_new_obj();
	std::string ops = strprintf("q %u.%02u 0 0 %u.%02u 0 0 cm /Im0 Do Q",
		media_w / 100, media_w % 100, media_h / 100, media_h % 100);
	pdf_begin_obj(content);
	fprintf(pdf, "<< /Length %u >>\nstream\n%s\nendstream\nendobj\n", (unsigned)ops.size(), ops.c_str());

	uint32 page = pdf_new_obj();
	pdf_begin_obj(page);
	fputs("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ", pdf);
	pdf_pt(pdf, media_w);
	fputc(' ', pdf);
	pdf_pt(pdf, media_h);
	fprintf(pdf, "] /Resources << /XObject << /Im0 %u 0 R >> >> /Contents %u 0 R >>\nendobj\n", len_obj - 1, content);
	pages.push_back(page);
	in_page = false;
	return kPrintOK;
}

#ifdef _WIN32
// The paper of this size the printer knows, else a custom one
static void win_set_paper(DEVMODEW *dm, const std::wstring &name, uint32 w_hpt, uint32 h_hpt)
{
	bool land = w_hpt > h_hpt;
	LONG pw = (LONG)((int64)(land ? h_hpt : w_hpt) * 254 / 7200);
	LONG ph = (LONG)((int64)(land ? w_hpt : h_hpt) * 254 / 7200);
	int n = DeviceCapabilitiesW(name.c_str(), NULL, DC_PAPERS, NULL, NULL);

	dm->dmFields |= DM_ORIENTATION | DM_PAPERSIZE;
	dm->dmOrientation = land ? DMORIENT_LANDSCAPE : DMORIENT_PORTRAIT;
	if (n > 0 && n < 1000) {
		std::vector<WORD> ids(n);
		std::vector<POINT> sz(n);
		if (DeviceCapabilitiesW(name.c_str(), NULL, DC_PAPERS, (LPWSTR)&ids[0], NULL) == n
		 && DeviceCapabilitiesW(name.c_str(), NULL, DC_PAPERSIZE, (LPWSTR)&sz[0], NULL) == n) {
			for (int i = 0; i < n; i++)
				if (labs(sz[i].x - pw) <= 20 && labs(sz[i].y - ph) <= 20) {
					dm->dmPaperSize = ids[i];
					dm->dmFields &= ~(DM_PAPERWIDTH | DM_PAPERLENGTH);
					return;
				}
		}
	}
	dm->dmPaperSize = DMPAPER_USER;
	dm->dmPaperWidth = pw;
	dm->dmPaperLength = ph;
	dm->dmFields |= DM_PAPERWIDTH | DM_PAPERLENGTH;
}

// One page image, inflated a strip at a time onto the whole sheet
static bool win_draw_page(HDC dc, FILE *f, const PageImage *im)
{
	int ox = GetDeviceCaps(dc, PHYSICALOFFSETX), oy = GetDeviceCaps(dc, PHYSICALOFFSETY);
	int pw = GetDeviceCaps(dc, PHYSICALWIDTH), ph = GetDeviceCaps(dc, PHYSICALHEIGHT);
	size_t src = (size_t)im->w * 3, dst = (src + 3) & ~(size_t)3;
	uint32 strip = (4 << 20) / dst;
	if (strip < 1)
		strip = 1;
	std::vector<uint8> in(65536), rgb(src), bits(dst * strip);
	long left = im->length;
	bool ok = true;

	BITMAPINFO bmi;
	memset(&bmi, 0, sizeof(bmi));
	bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
	bmi.bmiHeader.biWidth = im->w;
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 24;
	bmi.bmiHeader.biCompression = BI_RGB;
	z_stream z;
	memset(&z, 0, sizeof(z));
	if (fseek(f, im->start, SEEK_SET) || inflateInit(&z) != Z_OK)
		return false;
	SetStretchBltMode(dc, COLORONCOLOR);

	uint32 row = 0;
	while (ok && row < im->h) {
		uint32 n = im->h - row < strip ? im->h - row : strip;
		for (uint32 r = 0; ok && r < n; r++) {
			uint8 *q = &bits[(size_t)r * dst];
			z.next_out = &rgb[0];
			z.avail_out = src;
			while (z.avail_out) {
				if (!z.avail_in) {
					size_t got = fread(&in[0], 1, left < 65536 ? left : 65536, f);
					if (!got) {
						ok = false;
						break;
					}
					left -= got;
					z.next_in = &in[0];
					z.avail_in = got;
				}
				int e = inflate(&z, Z_NO_FLUSH);
				if (e != Z_OK && !(e == Z_STREAM_END && !z.avail_out)) {
					ok = false;
					break;
				}
			}
			for (uint32 x = 0; x < im->w; x++) {
				q[x * 3] = rgb[x * 3 + 2];
				q[x * 3 + 1] = rgb[x * 3 + 1];
				q[x * 3 + 2] = rgb[x * 3];
			}
		}
		if (!ok)
			break;
		bmi.bmiHeader.biHeight = -(LONG)n;	// top-down
		int y0 = (int)((int64)row * ph / im->h);
		int y1 = (int)((int64)(row + n) * ph / im->h);
		int e = StretchDIBits(dc, -ox, y0 - oy, pw, y1 - y0, 0, 0, im->w, n, &bits[0], &bmi, DIB_RGB_COLORS, SRCCOPY);
		if (e == 0 || e == GDI_ERROR)
			ok = false;
		row += n;
	}
	inflateEnd(&z);
	return ok;
}

static uint32 win_print(char *message, uint32 *job)
{
	std::wstring wname = win_printer(printer);
	HANDLE h = NULL;
	if (wname.empty() || !OpenPrinterW((LPWSTR)wname.c_str(), &h, NULL)) {
		to_macroman(message, 128, "The host has no such printer");
		return kPrintErr;
	}
	std::string name = from_wide(wname.c_str());
	const char *err = NULL;
	HDC dc = NULL;
	FILE *f = NULL;
	int id = 0;
	uint32 reps = 1;
	std::vector<uint8> dmbuf = win_devmode(h, wname);
	DEVMODEW *dm = dmbuf.empty() ? NULL : (DEVMODEW *)&dmbuf[0];
	const PageImage *cur = &images[0];
	std::wstring wtitle = to_wide(title.empty() ? "Untitled" : title);
	DOCINFOW di;

	if (!dm) {
		err = "The printer's settings cannot be read";
		goto out;
	}
	{
		int max_copies = DeviceCapabilitiesW(wname.c_str(), NULL, DC_COPIES, NULL, NULL);
		dm->dmFields |= DM_COPIES | DM_COLLATE;
		if (max_copies >= (int)copies)
			dm->dmCopies = copies;
		else {
			dm->dmCopies = 1;
			reps = copies;
		}
	}
	dm->dmCollate = DMCOLLATE_TRUE;
	win_set_paper(dm, wname, cur->media_w, cur->media_h);
	DocumentPropertiesW(NULL, h, (LPWSTR)wname.c_str(), dm, dm, DM_IN_BUFFER | DM_OUT_BUFFER);

	f = fopen(path.c_str(), "rb");
	dc = f ? CreateDCW(L"WINSPOOL", wname.c_str(), NULL, dm) : NULL;
	if (!dc) {
		err = f ? "The printer cannot be opened" : "The job cannot be read";
		goto out;
	}
	memset(&di, 0, sizeof(di));
	di.cbSize = sizeof(di);
	di.lpszDocName = wtitle.c_str();
	id = StartDocW(dc, &di);
	if (id <= 0) {
		err = "The printer did not take the job";
		goto out;
	}
	for (uint32 rep = 0; rep < reps && !err; rep++)
		for (size_t i = 0; i < images.size() && !err; i++) {
			const PageImage *im = &images[i];
			if (im->media_w != cur->media_w || im->media_h != cur->media_h) {
				win_set_paper(dm, wname, im->media_w, im->media_h);
				DocumentPropertiesW(NULL, h, (LPWSTR)wname.c_str(), dm, dm, DM_IN_BUFFER | DM_OUT_BUFFER);
				ResetDCW(dc, dm);
				cur = im;
			}
			if (StartPage(dc) <= 0 || !win_draw_page(dc, f, im) || EndPage(dc) <= 0)
				err = "The printer stopped taking the job";
		}
	if (err) {
		AbortDoc(dc);
		id = 0;
	} else if (EndDoc(dc) <= 0) {
		err = "The printer did not finish the job";
		id = 0;
	}

out:
	if (dc)
		DeleteDC(dc);
	if (f)
		fclose(f);
	ClosePrinter(h);
	if (err) {
		to_macroman(message, 128, err);
		return kPrintErr;
	}
	to_macroman(message, 128, "Sent to " + name);
	*job = id;
	return kPrintOK;
}
#endif

static uint32 do_end_job(char *message, uint32 *job)
{
	*job = 0;
	if (!in_job || in_page)
		return kPrintBadState;
	if (pages.empty()) {
		job_discard();
		return kPrintOK;
	}
	pdf_begin_obj(1);
	fputs("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n", pdf);
	pdf_begin_obj(2);
	fputs("<< /Type /Pages /Kids [", pdf);
	for (size_t i = 0; i < pages.size(); i++)
		fprintf(pdf, " %u 0 R", pages[i]);
	fprintf(pdf, " ] /Count %u >>\nendobj\n", (unsigned)pages.size());
	long xref = ftell(pdf);
	fprintf(pdf, "xref\n0 %u\n0000000000 65535 f \n", (unsigned)offsets.size());
	for (size_t i = 1; i < offsets.size(); i++)
		fprintf(pdf, "%010ld 00000 n \n", offsets[i]);
	fprintf(pdf, "trailer\n<< /Size %u /Root 1 0 R >>\nstartxref\n%ld\n%%%%EOF\n", (unsigned)offsets.size(), xref);
	int e = fclose(pdf);
	pdf = NULL;
	if (e != 0) {
		to_macroman(message, 128, "The host could not write the job");
		job_discard();
		return kPrintErr;
	}

	if (!save_to.empty()) {
		to_macroman(message, 128, "Saved as " + basename_of(path));
		path.clear();	// keep the file
		job_discard();
		return kPrintOK;
	}

#ifdef HAVE_CUPS
	{
		cups_dest_t *dest = cupsGetNamedDest(CUPS_HTTP_DEFAULT, printer.empty() ? NULL : printer.c_str(), NULL);
		int id = 0;
		if (dest) {
			cups_option_t *opts = NULL;
			int nopts = cupsAddOption("copies", strprintf("%u", copies).c_str(), 0, &opts);
			id = cupsPrintFile(dest->name, path.c_str(), title.c_str(), nopts, opts);
			cupsFreeOptions(nopts, opts);
		}
		if (id > 0) {
			const char *pname = cupsGetOption("printer-info", dest->num_options, dest->options);
			to_macroman(message, 128, std::string("Sent to ") + (pname && *pname ? pname : dest->name));
			*job = id;
		} else
			to_macroman(message, 128, dest ? cupsLastErrorString() : "The host has no such printer");
		if (dest)
			cupsFreeDests(1, dest);
		job_discard();		// CUPS has its own copy of the file
		return id > 0 ? kPrintOK : kPrintErr;
	}
#elif defined(_WIN32)
	{
		uint32 r = win_print(message, job);
		job_discard();
		return r;
	}
#else
	to_macroman(message, 128, "This host cannot print; choose a folder for PDFs");
	job_discard();
	return kPrintErr;
#endif
}


/*
 *  Init and exit
 */

void PrintHostInit(void)
{
	const char *p = PrefsFindString("printer");
	enabled = false;
	printer.clear();
	save_to.clear();
	if (p == NULL || *p == 0 || strcmp(p, "none") == 0)
		return;
	if (strcmp(p, "pdf") == 0) {
		const char *dir = PrefsFindString("printdir");
		struct stat st;
		if (dir == NULL || *dir == 0 || stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
			fprintf(stderr, "Host printer: printdir \"%s\" is not a folder\n", dir ? dir : "");
			return;
		}
		save_to = dir;
	} else if (strcmp(p, "default") != 0)
		printer = p;
#ifndef HOST_PRINTING
	if (save_to.empty())
		fprintf(stderr, "Host printer: this host can only save PDFs (printer pdf, printdir <folder>)\n");
#endif
	enabled = true;
	info_valid = info_busy = info_quit = false;
	info_want = true;		// ask the printer early
	info_thread = new std::thread(info_thread_func);
}

void PrintHostExit(void)
{
	if (!enabled)
		return;
	job_discard();
	{
		std::lock_guard<std::mutex> lock(info_lock);
		info_quit = true;
		info_cond.notify_all();
	}
	if (info_thread) {
		info_thread->join();
		delete info_thread;
		info_thread = NULL;
	}
	enabled = false;
}

bool PrintHostEnabled(void)
{
	return enabled;
}


/*
 *  Open() and Control() of the .VirtioPrint driver
 */

int16 PrintHostOpen(uint32 pb, uint32 dce)
{
	D(bug("PrintHostOpen\n"));
	return noErr;
}

// Mac memory [addr, addr + len) as a host pointer, NULL if it isn't all RAM
static const uint8 *mac_range(uint32 addr, uint32 len)
{
#ifdef SHEEPSHAVER
	uint32 base = RAMBase;
#else
	uint32 base = RAMBaseMac;
#endif
	if (addr < base || (uint64)addr + len > (uint64)base + RAMSize)
		return NULL;
	return Mac2HostAddr(addr);
}

int16 PrintHostControl(uint32 pb, uint32 dce)
{
	if (ReadMacInt16(pb + csCode) != PRINT_CSCODE)
		return controlErr;
	uint32 call = ReadMacInt32(pb + csParam);
	if (!mac_range(call, pcSize))
		return paramErr;

	uint32 op = ReadMacInt32(call + pcOp), a[7], b[7];
	for (int i = 0; i < 7; i++) {
		a[i] = ReadMacInt32(call + pcA + i * 4);
		b[i] = 0;
	}
	uint32 data_addr = ReadMacInt32(call + pcData);
	uint32 data_len = ReadMacInt32(call + pcDataLen);
	if (data_len > PRINT_MAX_DATA)
		return paramErr;
	const uint8 *data = data_len ? mac_range(data_addr, data_len) : NULL;
	if (data_len && !data)
		return paramErr;

	char payload[256];
	memset(payload, 0, sizeof(payload));
	uint32 status = kPrintErr;
	Info pi;

	switch (op) {
		case kPrintInfo:
			get_info(&pi);
			memcpy(payload, pi.name, 64);
			memcpy(payload + 64, pi.message, 128);
			b[0] = pi.state;
			b[1] = pi.n_media;
			b[2] = pi.def;
			b[3] = pi.color;
			status = kPrintOK;
			break;
		case kPrintMedia:
			get_info(&pi);
			if (a[0] >= pi.n_media) {
				status = kPrintNoMedia;
				break;
			}
			memcpy(payload, pi.media[a[0]].name, 64);
			for (int i = 0; i < 6; i++)
				b[i] = pi.media[a[0]].size[i];
			status = kPrintOK;
			break;
		case kPrintBeginJob: {
			char t[256];
			size_t n = data_len < sizeof(t) - 1 ? data_len : sizeof(t) - 1;
			memset(t, 0, sizeof(t));
			if (n)
				memcpy(t, data, n);
			status = do_begin_job(a[0], t);
			break;
		}
		case kPrintBeginPage:
			status = do_begin_page(a);
			break;
		case kPrintBand:
			status = do_band(a, data, data_len);
			break;
		case kPrintEndPage:
			status = do_end_page();
			break;
		case kPrintEndJob:
			status = do_end_job(payload, &b[0]);
			break;
		case kPrintAbort:
			job_discard();
			status = kPrintOK;
			break;
	}

	// a broken job is not worth finishing
	if (status != kPrintOK && status != kPrintNoMedia && op >= kPrintBeginPage && op < kPrintEndJob && in_job)
		job_discard();
	D(bug("PrintHostControl op %d, %u bytes -> %d\n", op, data_len, status));

	WriteMacInt32(call + pcStatus, status);
	for (int i = 0; i < 7; i++)
		WriteMacInt32(call + pcB + i * 4, b[i]);
	Host2Mac_memcpy(call + pcPayload, payload, sizeof(payload));
	return noErr;
}

#else	// !HAVE_ZLIB

void PrintHostInit(void) {}
void PrintHostExit(void) {}
bool PrintHostEnabled(void) { return false; }
int16 PrintHostOpen(uint32 pb, uint32 dce) { return openErr; }
int16 PrintHostControl(uint32 pb, uint32 dce) { return controlErr; }

#endif
