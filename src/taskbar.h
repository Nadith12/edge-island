#pragma once
#include <windows.h>
bool replaceTaskbars(int recoveryAttempt=0);
bool taskbarGuardRunning();
void refreshTaskbarGuard();
void restoreTaskbars();
int guardTaskbars(DWORD parent,int recoveryAttempt=0);
void prepareTrayOverflow();
bool trayOverflowActive(HWND source);
void showTrayOverflow(HWND owner,HWND source,POINT anchor,bool below,float scale,int recoveryAttempt);
void closeTrayOverflow();
