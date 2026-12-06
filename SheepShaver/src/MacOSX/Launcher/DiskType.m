//
//  DiskType.m
//  SheepShaver
//
//  Created by maximilian on 01.02.14.
//  Copyright 2014 __MyCompanyName__. All rights reserved.
//

#import "DiskType.h"


@implementation DiskType
-(id)init
{
	if ((self = [super init]) != nil)
		_scsiID = -1;
	return self;
}

-(int)scsiID
{
	return _scsiID;
}

-(void)setScsiID:(int)scsiID
{
	_scsiID=scsiID;
}

-(NSString*)path
{
	return _path;
}
-(BOOL)isCDROM
{
	return _isCDROM;
}

-(BOOL)isSCSI
{
	return _isSCSI;
}

-(void)setIsSCSI:(BOOL)scsi
{
	_isSCSI=scsi;
}

-(void)setPath:(NSString*)thePath
{
	_path = [thePath copy];
}
-(void)setIsCDROM:(BOOL)cdrom
{
	_isCDROM=cdrom;
}

-(NSString*)description {
	return [NSString stringWithFormat:@"DiskType, path:%@ isCDROM:%hhd", _path, _isCDROM];
}

@end
