/* Drive the production poll loop over a local Unix listener inherited from Python. */
#include "e30_onvif.c"
int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    credentials = argv[2];
    feed = argv[3];
    strcpy(base, "http://192.0.2.1:8081");
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < CLIENTS; ++i) clients[i].fd = -1;
    serve(atoi(argv[1]));
    return 0;
}
