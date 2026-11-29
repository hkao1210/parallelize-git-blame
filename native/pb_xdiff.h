#ifndef PB_XDIFF_H
#define PB_XDIFF_H

int pb_diff(const char *old_ptr, long old_size, const char *new_ptr, long new_size,
            unsigned long flags, long **out, long *count);
void pb_free(long *data);
unsigned long pb_flag_indent_heuristic(void);

#endif
