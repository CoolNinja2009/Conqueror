/* words.h: the words of the user interface that are different on each system. A text puts them between its parts:
 *
 *     "Move to the " W_BIN "?"
 *
 * The Windows text stays the same as before. docs/notes/product-voice.md has the rules for the words. */
#ifndef CONQUEROR_WORDS_H
#define CONQUEROR_WORDS_H

#ifdef _WIN32
#define W_OS       "Windows"            /* the system, for example "Windows can't set hotkeys now." */
#define W_OS_LETTER "W"
#define W_ERR_TEXT "error %u"        /* in brackets, its argument: W_ERR_ARG(code) */
#define W_ERR_ARG(e) (e)
#define W_ERROR "error"               /* in brackets, before a number */
#define W_BIN      "Recycle Bin"
#define W_NOTHING  "nothing to the registry or to %LOCALAPPDATA%"      /* "Conqueror writes ... in portable mode" */
#define W_NOTHING_REG "nothing to the registry"
#define W_PC       "This PC"
#define W_FM       "File Explorer"
#define W_EXE      ".exe"
#define W_SHORTCUT "shortcut"
#define W_SHORTCUTS "Shortcuts"
#define W_AS_EXPLORER ", as File Explorer"
#define W_FM_HELP "Folders on the desktop and in other apps open here, but the Control Panel and the Recycle Bin stay in File Explorer."
#define W_NORMAL_IS "The File Explorer layout"
#define W_FM_NOW "Folders open in Conqueror. File Explorer still opens the Control Panel and the Recycle Bin."
#define W_HELLO    "Windows Hello"
#define W_KEYS     "Windows Credential Manager"
#define W_CODE     "Code.exe"
#define W_SHELL    "Command Prompt"
#define W_FM_FAILED "File Explorer didn't open."
#define W_NO_PTY "The terminal needs Windows 10 version 1809 or later."
#define W_COUNTS ", but File Explorer counts in 1,024s."
#define W_BAD_CHARS "\\ / : * ? \" < > |"
#define W_INSTALLER "winget"
#define W_PLAYERS  "mpv or VLC"
#define W_ONE_PLAYER "one"
#define W_OS_OWN   "Windows'"
#define W_LINK_FOLDERS "Junction and symlink folders"
#define W_MOTION_FROM "Follow Windows uses Animation effects in Windows Settings > Accessibility > Visual effects."
#define W_AS_EXPLORER_DOES ", as File Explorer does"
#define W_LIKE_EXPLORER ", which looks like File Explorer"
#define W_DEFAULT_PLAYER "the Windows default player"
#else
#define W_OS       "Linux"
#define W_OS_LETTER "A"               /* automatic: the accent colour of the desktop */
#define W_ERR_TEXT "%s"
#define W_ERR_ARG(e) shell_error_text(e)     /* "No space left on device" */
#define W_ERROR    "system error"
#define W_BIN      "Trash"
#define W_NOTHING  "nothing to your home folder"
#define W_NOTHING_REG "nothing to your home folder"
#define W_PC       "Computer"
#define W_FM       "the other file manager"
#define W_EXE      ""
#define W_SHORTCUT "link"
#define W_SHORTCUTS "Links"
#define W_AS_EXPLORER ""
#define W_FM_HELP  "Folders that other apps open show here."
#define W_NORMAL_IS "A plain layout without glass"
#define W_FM_NOW "Folders open in Conqueror."
#define W_HELLO    "the keyring"
#define W_KEYS     "the keyring of your desktop"
#define W_CODE     "code"
#define W_SHELL    "the shell"
#define W_FM_FAILED "No other file manager opened."
#define W_NO_PTY "The terminal needs pseudo terminals (/dev/ptmx), and this system has none."
#define W_COUNTS ", but some file managers count in 1,024s."
#define W_BAD_CHARS "/"
#define W_INSTALLER "The package manager"
#define W_PLAYERS  "mpv"
#define W_ONE_PLAYER "it"
#define W_OS_OWN   "the system's"
#define W_LINK_FOLDERS "Linked folders"
#define W_MOTION_FROM "Follow Linux uses the animation setting of your desktop."
#define W_AS_EXPLORER_DOES ""
#define W_LIKE_EXPLORER ""
#define W_DEFAULT_PLAYER "the default player of your desktop"
#endif

/* Examples of full paths in messages and empty fields. */
#ifdef _WIN32
#define W_EX_HOME "C:\\Users\\Name"
#define W_EX_DATA "C:\\Data"
#define W_EX_SEP "\\"
#else
#define W_EX_HOME "/home/name"
#define W_EX_DATA "/data"
#define W_EX_SEP "/"
#endif

#define W_WIDE_(s) L##s
#define W_WIDE(s)  W_WIDE_(s)      /* the word as a wide string */

#endif
