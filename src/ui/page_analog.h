#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include "analog_pipe/analog_pipe.h"
#include "ui/ui_main_menu.h"

extern page_pack_t pp_analog;

void page_analog_get_selection(ap_module_selection_t *out);

#ifdef __cplusplus
}
#endif
