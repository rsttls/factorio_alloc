// Renames the functions which the allocator replaces. The sanitizers bring
// their own malloc, so both can live in one process. Test programs which are
// compiled with this header use the allocator, all others use the sanitizer's.
#ifndef FA_SAN_RENAME_H
#define FA_SAN_RENAME_H

#define __register_atfork fa_san___register_atfork
#define malloc fa_san_malloc
#define calloc fa_san_calloc
#define free fa_san_free
#define cfree fa_san_cfree
#define malloc_usable_size fa_san_malloc_usable_size
#define malloc_trim fa_san_malloc_trim
#define mallopt fa_san_mallopt
#define realloc fa_san_realloc
#define reallocarray fa_san_reallocarray
#define posix_memalign fa_san_posix_memalign
#define aligned_alloc fa_san_aligned_alloc
#define memalign fa_san_memalign
#define valloc fa_san_valloc
#define pvalloc fa_san_pvalloc
#define _Znwm fa_san__Znwm
#define _Znam fa_san__Znam
#define _ZnwmRKSt9nothrow_t fa_san__ZnwmRKSt9nothrow_t
#define _ZnamRKSt9nothrow_t fa_san__ZnamRKSt9nothrow_t
#define _ZnwmSt11align_val_t fa_san__ZnwmSt11align_val_t
#define _ZnamSt11align_val_t fa_san__ZnamSt11align_val_t
#define _ZnwmSt11align_val_tRKSt9nothrow_t fa_san__ZnwmSt11align_val_tRKSt9nothrow_t
#define _ZnamSt11align_val_tRKSt9nothrow_t fa_san__ZnamSt11align_val_tRKSt9nothrow_t
#define _ZdlPv fa_san__ZdlPv
#define _ZdaPv fa_san__ZdaPv
#define _ZdlPvm fa_san__ZdlPvm
#define _ZdaPvm fa_san__ZdaPvm
#define _ZdlPvRKSt9nothrow_t fa_san__ZdlPvRKSt9nothrow_t
#define _ZdaPvRKSt9nothrow_t fa_san__ZdaPvRKSt9nothrow_t
#define _ZdlPvSt11align_val_t fa_san__ZdlPvSt11align_val_t
#define _ZdaPvSt11align_val_t fa_san__ZdaPvSt11align_val_t
#define _ZdlPvmSt11align_val_t fa_san__ZdlPvmSt11align_val_t
#define _ZdaPvmSt11align_val_t fa_san__ZdaPvmSt11align_val_t
#define _ZdlPvSt11align_val_tRKSt9nothrow_t fa_san__ZdlPvSt11align_val_tRKSt9nothrow_t
#define _ZdaPvSt11align_val_tRKSt9nothrow_t fa_san__ZdaPvSt11align_val_tRKSt9nothrow_t

#endif
