//-----------------------------------------------------------------------------
// Kilo68k Stage 6A.5: link-time configuration markers of libsdfat.
//
// FATFS_DIR_EOD: a library built with end-of-directory termination defines
// the absolute symbol fatfs_cfg_dir_eod (no storage, no code). An application
// that requires these semantics references it at link time
// (ld --require-defined=fatfs_cfg_dir_eod, see kilo68k/Makefile), so it cannot
// be linked silently against a full-scan library. The marker lives in its own
// object so that the code of the other library objects is unchanged; it is
// linked only into applications that require it.
//-----------------------------------------------------------------------------
#include "fat_opts.h"

#if FATFS_DIR_EOD
__asm__(".globl fatfs_cfg_dir_eod\n\t.set fatfs_cfg_dir_eod, 1");
#endif

typedef int fatfs_config_unit;  // keeps the translation unit non-empty
