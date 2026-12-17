/* Inert SD/FAT stand-ins for the editor/terminal host suites (test.c), which
 * link main.c and therefore the Open path but never press Ctrl-O.
 * BSD-2-Clause; see ../LICENSE. A mount attempt fails cleanly; any other
 * filesystem call would indicate an unexpected Open and aborts the test. */
#include <stdlib.h>
#include <sdfat.h>

bool SD_check_support(void) { return false; }
SDInitStatus SD_initialize(SDCard *sd) { (void)sd; abort(); }
bool SD_read_block(SDCard *sd, uint32_t block, void *buf) { (void)sd; (void)block; (void)buf; abort(); }
int fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) { (void)rd; (void)wr; abort(); }
void *fl_fopen(const char *path, const char *mode) { (void)path; (void)mode; abort(); }
int fl_lookup(const char *path, int policy, struct fl_lookup_result *out) { (void)path; (void)policy; (void)out; abort(); }
int fl_last_error(void) { abort(); }
int fl_fclose(void *f) { (void)f; abort(); }
int fl_fseek(void *f, long offset, int origin) { (void)f; (void)offset; (void)origin; abort(); }
long fl_ftell(void *f) { (void)f; abort(); }
int fl_fread(void *buffer, int size, int count, void *f) { (void)buffer; (void)size; (void)count; (void)f; abort(); }
/* FIO-SAVE: the Save path is linked but never reached by these suites */
bool SD_write_block(SDCard *sd, uint32_t block, void *buf) { (void)sd; (void)block; (void)buf; abort(); }
uint32_t SD_get_size(SDCard *sd) { (void)sd; abort(); }
void *fl_fcreate(const char *path) { (void)path; abort(); }
int fl_fwrite(const void *data, int size, int count, void *f) { (void)data; (void)size; (void)count; (void)f; abort(); }
void fl_shutdown(void) { abort(); }
int fl_get_geometry(struct fl_geometry *out) { (void)out; abort(); }
/* Stage 3D: replacement entry points (not used by these tests) */
int fl_exchange(const char *a, const char *b, int *o) { (void)a; (void)b; (void)o; abort(); }
int fl_exchange_check(const char *a, const char *b) { (void)a; (void)b; abort(); }
int fl_free_clusters_at_least(uint32 need) { (void)need; abort(); }
int fl_remove(const char *p) { (void)p; abort(); }
int fl_last_rollback_error(void) { abort(); }
