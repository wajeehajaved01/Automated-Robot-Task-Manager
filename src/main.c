#include "ui/app.h"

int main(int argc, char **argv)
{
    WsApp *app = ws_app_new();
    int status = ws_app_run(app, &argc, &argv);

    ws_app_free(app);
    return status;
}
