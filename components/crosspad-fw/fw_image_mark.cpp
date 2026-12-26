#include "fw_image_desc.h"

#include <stdio.h>

bool fw_image_hands_over(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fw_image_mark_t mark;
    const bool hands = fseek(f, FW_MARK_FILE_OFFSET, SEEK_SET) == 0 && fread(&mark, sizeof(mark), 1, f) == 1 &&
                       fw_image_mark_hands_over(&mark);
    fclose(f);
    return hands;
}
