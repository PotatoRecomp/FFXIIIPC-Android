/* Thin Windows host executable entrypoint delegating to portable rt_main(). */
#include "rt.h"

int main(int argc, char **argv) {
    return rt_main(argc, argv);
}
