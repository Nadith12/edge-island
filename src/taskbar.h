#pragma once
#include <windows.h>
bool replaceTaskbars();
void restoreTaskbars();
int guardTaskbars(DWORD parent);
void prepareTrayOverflow();
void showTrayOverflow(HWND owner,POINT anchor,bool below);
void closeTrayOverflow();
