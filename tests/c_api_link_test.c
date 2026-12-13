/* Every function the installed C headers declare can be linked: this file
 * takes the address of each one, so a declaration with no implementation
 * fails the build here ("symbol(s) not found"). Through 1.0.26
 * include/c4/c4m.h declared 28 functions that nothing implemented.
 * tools/check_c_api.cmake checks that this file names every function the
 * installed C headers declare, so a new declaration can't skip this pin. */
#include <stdio.h>
#include "c4/c4.h"

typedef void (*any_fn)(void);

int main(void) {
    any_fn fns[] = {
        (any_fn)&c4_id_new,
        (any_fn)&c4_id_free,
        (any_fn)&c4_identify,
        (any_fn)&c4_identify_fd,
        (any_fn)&c4_identify_file,
        (any_fn)&c4_looks_like_c4m,
        (any_fn)&c4_identify_c4m_aware,
        (any_fn)&c4_id_string,
        (any_fn)&c4_id_parse,
        (any_fn)&c4_id_compare,
        (any_fn)&c4_id_equal,
        (any_fn)&c4_id_digest,
        (any_fn)&c4_id_from_digest,
        (any_fn)&c4_tree_id,
    };
    for (size_t i = 0; i < sizeof fns / sizeof fns[0]; i++) {
        if (fns[i] == NULL) {
            printf("function %zu has no address\n", i);
            return 1;
        }
    }
    printf("%zu functions linked\n", sizeof fns / sizeof fns[0]);
    return 0;
}
