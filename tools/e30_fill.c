/* Takes up space on the camera's card for the card-full test:  e30_fill PATH MIB
 * The file is allocated, not written, so it takes seconds. Delete it to undo.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int fd;
    off_t size;
    if (argc != 3) { fprintf(stderr, "usage: e30_fill PATH MIB\n"); return 2; }
    size = (off_t)strtoull(argv[2], NULL, 0) << 20;
    fd = open(argv[1], O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) { perror(argv[1]); return 1; }
    if (fallocate(fd, 0, 0, size)) { perror("fallocate"); close(fd); unlink(argv[1]); return 1; }
    return close(fd) ? 1 : 0;
}
