#include "app.hpp"

int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    ytm::App app;
    if (app.init()) {
        app.run();
    }
    app.shutdown();
    return 0;
}
