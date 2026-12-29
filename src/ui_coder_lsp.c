/* ui_coder_lsp.c */
#include "ui_coder.h"
int  coder_lsp_complete_items(uint32_t uid, CoderCompletion *out, int i) { (void)uid; (void)out; (void)i; return 0; }
void coder_lsp_complete_ask(uint32_t uid, BareTextPos at, int start) { (void)uid; (void)at; (void)start; }
bool coder_lsp_complete_again(uint32_t uid) { (void)uid; return false; }
void coder_lsp_complete_stop(void) {}
bool coder_lsp_trigger(uint32_t uid, char c) { (void)uid; (void)c; return false; }
bool coder_lsp_complete_apply(uint32_t uid, int i, BareTextPos s, BareTextPos c) { (void)uid; (void)i; (void)s; (void)c; return false; }
