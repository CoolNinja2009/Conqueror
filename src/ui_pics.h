/* ui_pics.h: the picture of any file that has one (pics.h), for the thumbnails, the preview pane, the Details pane and Quick look. */
#ifndef CONQUEROR_UI_PICS_H
#define CONQUEROR_UI_PICS_H

#include "app.h"

typedef enum UiPic { UI_PIC_WAIT, UI_PIC_READY, UI_PIC_NONE } UiPic;

/* Each frame, as bare_picture. width and height are pixels of the screen; height 0 keeps the shape of the picture. An online-only file
 * is not read. */
UiPic ui_file_picture(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, int width, int height, BareImage *img);
/* The same for a copy of an entry of an archive, whose size and time are not known. */
UiPic ui_copy_picture(const wchar_t *copy, int width, int height, BareImage *img);
bool ui_pic_class_shows(const char *ext);          /* a pane shows a picture for this extension (videos too) */
/* It is known that the file has no picture, so its text can show. */
bool ui_pic_gone(const wchar_t *path, uint64_t size, uint64_t mtime);
/* The whole picture in a box of w x h at most, in its own shape. ext: for a light area behind a drawing. */
void ui_pic_whole(BareImage img, float w, float h, const char *ext, float radius);

#endif
