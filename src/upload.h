/* Wi-Fi upload server, alive while the Upload screen is open. */
#ifndef SLEEVE_UPLOAD_H
#define SLEEVE_UPLOAD_H

typedef struct {
    int running, port, clients, files_done, bad_codes, changed;
    char ip[64], code[8];
    char current[256], last[256];     /* file being received, last one saved */
    long long cur_done, cur_total;
} UploadStatus;

int  upload_start(int port, int with_code);   /* 0 on success */
void upload_stop(void);
void upload_status(UploadStatus *out);
int  upload_take_update(void);   /* 1 once after a newer Sleeve was sent */
int  upload_take_backup(void);                /* 1 once after the phone sent a backup */
int  upload_take_changed(void);               /* 1 once after files were added or deleted */

#endif
