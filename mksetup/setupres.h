#ifndef SETUPRES_H
#define SETUPRES_H

#ifndef IDC_STATIC
#define IDC_STATIC          (-1)
#endif

/* installer wizard pages */
#define IDD_WELCOME         101
#define IDD_LICENSE         102
#define IDD_PROGDIR         103
#define IDD_STARTMENU       104
#define IDD_READY           105
#define IDD_PROGRESS        106
#define IDD_EXIT            107

/* uninstaller */
#define IDD_UNINSTALL       110

/* the original setup's pictures (htmltads/win32/su_*.bmp) */
#define IDB_SIDE            120
#define IDB_ARROW           121
#define IDB_CHECK           122

#define IDC_TITLE           1001
#define IDC_INTRO           1002
#define IDC_TEXT            1003
#define IDC_DIR             1004
#define IDC_BROWSE          1005
#define IDC_FOLDER          1006
#define IDC_FOLDERS         1007
#define IDC_DESKTOP         1008
#define IDC_PROGRESS        1009
#define IDC_STATUS          1010
#define IDC_DONE            1011
#define IDC_EXIT            1012
#define IDC_RESUME          1013

/* the step markers and labels: IDC_STEP1 + n, IDC_LABEL1 + n */
#define IDC_STEP1           1101
#define IDC_LABEL1          1201

#endif
