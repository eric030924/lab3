#include <QtWidgets>

class Editor : public QMainWindow {
    QPlainTextEdit *text;
    QString currentPath;

    bool saveTo(const QString &path) {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return false;
        QByteArray data = text->toPlainText().toUtf8();
        if (file.write(data) != data.size() || !file.commit()) return false;
        currentPath = path;
        text->document()->setModified(false);
        setWindowTitle(QFileInfo(path).fileName() + "[*] - Lab3 Editor");
        statusBar()->showMessage("Saved " + path);
        return true;
    }

    bool save(bool choosePath = false) {
        QString path = currentPath;
        if (choosePath || path.isEmpty())
            path = QFileDialog::getSaveFileName(this, "Save text file", path, "Text files (*.txt);;All files (*)");
        if (path.isEmpty()) return false;
        if (saveTo(path)) return true;
        QMessageBox::warning(this, "Save failed", "The file could not be saved. Check its path and permissions.");
        return false;
    }

    bool confirmChanges() {
        if (!text->document()->isModified()) return true;
        auto answer = QMessageBox::question(this, "Unsaved changes", "Save your changes?",
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
        return answer == QMessageBox::Discard || (answer == QMessageBox::Save && save());
    }

    bool load(const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return false;
        QByteArray data = file.readAll();
        if (file.error() != QFileDevice::NoError) return false;
        text->setPlainText(QString::fromUtf8(data));
        currentPath = path;
        text->document()->setModified(false);
        setWindowTitle(QFileInfo(path).fileName() + "[*] - Lab3 Editor");
        statusBar()->showMessage("Opened " + path);
        return true;
    }

protected:
    void closeEvent(QCloseEvent *event) override {
        if (confirmChanges()) event->accept(); else event->ignore();
    }

public:
    Editor() {
        text = new QPlainTextEdit(this);
        text->setFont(QFont("Monospace", 12));
        setCentralWidget(text);
        resize(850, 580);
        setWindowTitle("Untitled[*] - Lab3 Editor");
        auto fileMenu = menuBar()->addMenu("&File");
        auto newAction = fileMenu->addAction("&New"); newAction->setShortcut(QKeySequence::New);
        auto openAction = fileMenu->addAction("&Open"); openAction->setShortcut(QKeySequence::Open);
        auto saveAction = fileMenu->addAction("&Save"); saveAction->setShortcut(QKeySequence::Save);
        auto saveAsAction = fileMenu->addAction("Save &As"); saveAsAction->setShortcut(QKeySequence::SaveAs);
        auto quitAction = fileMenu->addAction("&Quit"); quitAction->setShortcut(QKeySequence::Quit);
        auto editMenu = menuBar()->addMenu("&Edit");
        auto undoAction = editMenu->addAction("Undo"); undoAction->setShortcut(QKeySequence::Undo);
        auto redoAction = editMenu->addAction("Redo"); redoAction->setShortcut(QKeySequence::Redo);
        auto cutAction = editMenu->addAction("Cut"); cutAction->setShortcut(QKeySequence::Cut);
        auto copyAction = editMenu->addAction("Copy"); copyAction->setShortcut(QKeySequence::Copy);
        auto pasteAction = editMenu->addAction("Paste"); pasteAction->setShortcut(QKeySequence::Paste);
        auto findAction = editMenu->addAction("Find"); findAction->setShortcut(QKeySequence::Find);
        connect(newAction, &QAction::triggered, this, [this] {
            if (!confirmChanges()) return;
            text->clear(); currentPath.clear(); text->document()->setModified(false);
            setWindowTitle("Untitled[*] - Lab3 Editor");
        });
        connect(openAction, &QAction::triggered, this, [this] {
            if (!confirmChanges()) return;
            QString path = QFileDialog::getOpenFileName(this, "Open text file");
            if (!path.isEmpty() && !load(path)) QMessageBox::warning(this, "Open failed", "Cannot read " + path);
        });
        connect(saveAction, &QAction::triggered, this, [this] { save(); });
        connect(saveAsAction, &QAction::triggered, this, [this] { save(true); });
        connect(quitAction, &QAction::triggered, this, &QWidget::close);
        connect(undoAction, &QAction::triggered, text, &QPlainTextEdit::undo);
        connect(redoAction, &QAction::triggered, text, &QPlainTextEdit::redo);
        connect(cutAction, &QAction::triggered, text, &QPlainTextEdit::cut);
        connect(copyAction, &QAction::triggered, text, &QPlainTextEdit::copy);
        connect(pasteAction, &QAction::triggered, text, &QPlainTextEdit::paste);
        connect(findAction, &QAction::triggered, this, [this] {
            bool ok;
            QString needle = QInputDialog::getText(this, "Find", "Search text", QLineEdit::Normal, "", &ok);
            if (ok && !needle.isEmpty() && !text->find(needle)) {
                text->moveCursor(QTextCursor::Start);
                text->find(needle);
            }
        });
        connect(text->document(), &QTextDocument::modificationChanged, this, &QWidget::setWindowModified);
        statusBar()->showMessage("UTF-8 text editor | New / Open / Save / Save As");
    }

    int selfTest(const QString &screenshot) {
        QTemporaryDir dir;
        if (!dir.isValid()) return 1;
        const QString expected = QString::fromUtf8("Lab3 Qt Editor\n한글 파일 저장과 다시 열기\nSignals and slots\n");
        text->setPlainText(expected);
        QString path = dir.filePath("한글 sample.txt");
        if (!saveTo(path)) return 2;
        text->clear();
        if (!load(path) || text->toPlainText() != expected) return 3;
        text->moveCursor(QTextCursor::End);
        text->insertPlainText("undo test"); text->undo();
        if (text->toPlainText() != expected) return 4;
        if (!screenshot.isEmpty() && !grab().save(screenshot)) return 5;
        qInfo("EDITOR PASS: UTF-8 save/open/undo verified");
        return 0;
    }
};

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    Editor window;
    window.show();
    if (app.arguments().contains("--self-test")) {
        QString screenshot = app.arguments().size() > 2 ? app.arguments()[2] : QString();
        QTimer::singleShot(100, [&, screenshot] { app.exit(window.selfTest(screenshot)); });
    }
    return app.exec();
}
