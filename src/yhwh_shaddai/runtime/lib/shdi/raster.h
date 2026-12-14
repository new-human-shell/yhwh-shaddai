#ifndef SHDI_RASTER_H
#define SHDI_RASTER_H

#include "screen.h"

#include <stdio.h>

typedef struct ShdiRaster ShdiRaster;

/* Font is an optional filename, and zero pixels selects the default size. */
void shdi_raster_set_shaddai(bool);
ShdiRaster *shdi_raster_snapshot(const char *font, int pixels, int cols, int rows);
ShdiRaster *shdi_raster_drm(const char *card, const char *font, int pixels);
void shdi_raster_size(const ShdiRaster *, int *cols, int *rows);
void shdi_raster_cell_size(const ShdiRaster *, int *width, int *height);
int shdi_raster_event_fd(const ShdiRaster *);
bool shdi_raster_service(ShdiRaster *);
bool shdi_raster_suspend(ShdiRaster *);
bool shdi_raster_resume(ShdiRaster *);
/* GPM reports one-based positions. The resulting workspace cell is zero-based. */
void shdi_raster_pointer(ShdiRaster *, int grid_cols, int grid_rows, int x, int y,
                         int dx, int dy, int sensitivity, int *col, int *row);
bool shdi_raster_pointer_present(ShdiRaster *);
bool shdi_raster_pointer_clear(ShdiRaster *);
bool shdi_raster_present(ShdiRaster *, const Screen *);
bool shdi_raster_write_ppm(const ShdiRaster *, FILE *);
void shdi_raster_close(ShdiRaster *);

#endif
