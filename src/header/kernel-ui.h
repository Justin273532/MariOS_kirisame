#ifndef KERNEL_UI_H
#define KERNEL_UI_H
#include "driver/keyboard.h"
void kernel_ui_initialize(void);
bool kernel_ui_handle(struct KeyboardEvent event);
bool kernel_ui_active(void);
#endif
