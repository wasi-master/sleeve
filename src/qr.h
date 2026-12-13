/* A small QR code maker: text as bytes, sizes 1 to 6 (up to 134 characters). */
#ifndef SLEEVE_QR_H
#define SLEEVE_QR_H

#define QR_MAX 41
/* Fills m (row by row, 1 is black). Returns the side in squares, 0 if the text is too long. */
int qr_make(const char *text, unsigned char m[QR_MAX * QR_MAX]);

#endif
