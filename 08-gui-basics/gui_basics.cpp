/* Lab3 step 8: Qt lecture p11 and p16-18, event loop and clicked connection. */
#include <QtWidgets>
#include <iostream>

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    const bool selfTest = argc > 1 && QString::fromLocal8Bit(argv[1]) == "--self-test";
    if ((selfTest && argc != 3) || (!selfTest && argc != 1)) {
        std::cerr << "Usage: gui_basics [--self-test screenshot.png]\n";
        return 2;
    }
    QWidget window;
    window.setWindowTitle("Lab3 Step 8 - Qt Signal and Slot");
    auto layout = new QVBoxLayout(&window);
    auto title = new QLabel("Hello Qt World!", &window);
    auto button = new QPushButton("Click Me!", &window);
    auto status = new QLabel("Button clicked: 0", &window);
    layout->addWidget(title);
    layout->addWidget(button);
    layout->addWidget(status);
    int clicks = 0;
    QObject::connect(button, &QPushButton::clicked, &window, [&] {
        ++clicks;
        status->setText(QString("Button clicked: %1").arg(clicks));
        std::cout << "clicked! count=" << clicks << std::endl;
    });
    window.resize(500, 220);
    window.show();
    if (selfTest) {
        const QString screenshot = QString::fromLocal8Bit(argv[2]);
        QTimer::singleShot(100, &window, [button] { button->click(); });
        QTimer::singleShot(250, &window, [&, screenshot] {
            const bool correct = clicks == 1 && status->text() == "Button clicked: 1";
            const bool saved = window.grab().save(screenshot);
            std::cout << (correct && saved ? "GUI BASICS PASS: clicked signal updated label and screenshot saved"
                                          : "GUI BASICS FAIL") << std::endl;
            app.exit(correct && saved ? 0 : 1);
        });
    }
    return app.exec();
}
