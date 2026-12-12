/* opus_nosilk.c: stand-ins for the three ways into Opus's speech (SILK) encoder, for hk3tx-lean.
 * The camera's sound goes through Opus's general coder alone, so with these linked ahead of libopus
 * the speech encoder is left out of the program. Decoding a viewer's voice is not touched. */
int silk_Get_Encoder_Size(int *bytes) { *bytes = 8; return 0; }
int silk_InitEncoder(void *state, int arch, void *status) { (void)state; (void)arch; (void)status; return 0; }
int silk_Encode(void *state, void *control, const short *in, int n, void *range, int *bytes, int prefill, int activity)
{
    (void)state; (void)control; (void)in; (void)n; (void)range; (void)bytes; (void)prefill; (void)activity;
    return -1;
}
