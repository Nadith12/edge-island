#pragma once
#include <windows.h>
bool replaceTaskbars(int recoveryAttempt=0);
bool taskbarGuardRunning();
void refreshTaskbarGuard();
void restoreTaskbars();
int guardTaskbars(DWORD parent,int recoveryAttempt=0);
void prepareTrayOverflow();
void showTrayOverflow(HWND owner,POINT anchor,bool below,float scale,int recoveryAttempt);
void closeTrayOverflow();
