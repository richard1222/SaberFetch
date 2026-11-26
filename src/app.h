/* app.h - SaberFetch identity and paths.
 *
 * The working name lives HERE and in the Makefile TITLE line only:
 * Rich has not confirmed "SaberFetch" yet, so a rename touches
 * app.h + Makefile and nothing else in the code. */
#ifndef SF_APP_H
#define SF_APP_H

#define APP_NAME        "SaberFetch"
#define APP_VERSION     "1.00"
#define APP_TITLE_ID    "DWNL00001"
#define APP_AUTHOR      "Richard (Saber)"

/* USRDIR of the installed app (created by the package install). */
#define SF_USRDIR       "/dev_hdd0/game/" APP_TITLE_ID "/USRDIR/"
#define SF_ASSETS       SF_USRDIR
#define SF_LOG_PATH     SF_USRDIR "fetch.log"
#define SF_LINKS_PATH   SF_USRDIR "links.txt"
#define SF_CA_PATH      SF_USRDIR "certs/cacert.pem"
#define SF_FONT_PATH    SF_USRDIR "fonts/NotoSans-Regular.ttf"

#define SF_USER_AGENT   APP_NAME "/" APP_VERSION " (PS3; " APP_AUTHOR ")"

#endif
