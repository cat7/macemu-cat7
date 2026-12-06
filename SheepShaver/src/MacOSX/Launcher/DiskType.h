//
//  DiskType.h
//  SheepShaver
//
//  Created by maximilian on 01.02.14.
//  Copyright 2014 __MyCompanyName__. All rights reserved.
//

#import <Cocoa/Cocoa.h>


@interface DiskType : NSObject {
	NSString* _path;
	BOOL _isCDROM;
	BOOL _isSCSI;
	int _scsiID;		// 0..6 on the SCSI bus, -1 if not chosen yet
}

-(NSString*)path;
-(BOOL)isCDROM;
-(BOOL)isSCSI;
-(int)scsiID;

-(void)setPath:(NSString*)thePath;
-(void)setIsCDROM:(BOOL)cdrom;
-(void)setIsSCSI:(BOOL)scsi;
-(void)setScsiID:(int)scsiID;

@end
