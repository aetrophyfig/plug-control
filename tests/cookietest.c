#include "pc_core.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) { char *r = add_cookies(argv[1], argv + 2, argc - 2); fputs(r ? r : "(null)", stdout); free(r); return 0; }
