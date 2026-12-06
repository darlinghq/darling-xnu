#ifndef DARLING_PROTECTION_CLASS_H
#define DARLING_PROTECTION_CLASS_H
// QUIRK: the data protection class of a file or directory. Linux files have none, so this is what macOS reports for
// an object whose class was never set: class C (3) for a regular file and 0 for a directory. Not documented.
// Evidence: black-box observation of F_GETPROTECTIONCLASS on macOS 27.0.1 (tier 2), recorded in fcntl.c. F_GETPROTECTIONCLASS and
// ATTR_CMN_DATA_PROTECT_FLAGS (getattrlist) answer from here. Inference: that getattrlist reports the same class, and
// that any other kind of object (symlink, FIFO, device) has no value there (-1 here). What getattrlist reports depends
// on the volume: black-box observation on x86_64 (tier 2) gave 3 for files, directories, FIFOs and symbolic links on
// macOS 26.7.3, and 0 for files, directories and symbolic links and 4 for a FIFO on 10.14.4.
static inline int darling_protection_class_of_mode(unsigned int mode)
{
	switch (mode & 0170000)
	{
		case 0100000: // regular file
			return 3;
		case 0040000: // directory
			return 0;
		default:
			return -1;
	}
}

#endif
