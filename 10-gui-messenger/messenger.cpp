#include <QtWidgets>
#include <QtNetwork>
#include <memory>
#include "file_transfer.h"

class Messenger : public QWidget {
    QTcpSocket socket;
    QByteArray pending;
    QLineEdit *host, *name, *room, *message;
    QSpinBox *port;
    QPlainTextEdit *log;
    QPushButton *connectButton, *joinButton, *sendButton, *fileButton, *cancelButton, *folderButton;
    QLabel *folderLabel, *transferStatus;
    QProgressBar *sendProgress;
    QTreeWidget *transferList;
    QTimer pump, receiptDeadline, incomingWatch;
    std::unique_ptr<FileTransfer::Receiver> receiver;
    std::unique_ptr<QFile> outgoing;
    FileTransfer::Descriptor outgoingInfo;
    QString outgoingId, receiveDirectory;
    qint64 queuedBytes = 0;
    int sequence = 0, expectedReceipts = 0;
    QSet<QString> acknowledgers;
    QHash<QString, QTreeWidgetItem *> incomingRows;
    QHash<QString, qint64> incomingActivity;
    bool registered = false, outgoingEnded = false;
    QString testDirectory, testName;
    QStringList transcript;
    bool testSent = false, receivedVerified = false, senderVerified = false, testClosing = false;

    void append(const QString &line) {
        log->appendPlainText(line);
        transcript.append(line);
        if (transcript.size() > 1000) transcript.removeFirst();
    }

    bool sendRecord(const QByteArray &line) {
        if (socket.state() != QAbstractSocket::ConnectedState) return false;
        if (socket.bytesToWrite() + line.size() > 2 * 1024 * 1024) {
            append("Outgoing queue is full. Wait before sending again.");
            return false;
        }
        if (socket.write(line + '\n') < 0) {
            append("Send failed: " + socket.errorString());
            return false;
        }
        return true;
    }

    void updateButtons() {
        bool connected = socket.state() == QAbstractSocket::ConnectedState;
        connectButton->setText(connected ? "Disconnect" : "Connect / Register");
        joinButton->setEnabled(registered);
        sendButton->setEnabled(registered);
        fileButton->setEnabled(registered && outgoingId.isEmpty());
        cancelButton->setEnabled(!outgoingId.isEmpty());
        folderButton->setEnabled(outgoingId.isEmpty() && incomingActivity.isEmpty());
        name->setEnabled(!connected);
    }

    void resetOutgoing() {
        pump.stop();
        receiptDeadline.stop();
        outgoing.reset();
        outgoingId.clear();
        outgoingEnded = false;
        expectedReceipts = 0;
        acknowledgers.clear();
        updateButtons();
    }

    void cancelOutgoing(const QString &reason, bool notify = true) {
        if (outgoingId.isEmpty()) return;
        if (notify) sendRecord("FCANCEL\t" + outgoingId.toUtf8());
        append("Send cancelled: " + reason);
        if (outgoingEnded) append("Files already saved by a receiver are kept; cancellation discards unfinished files.");
        transferStatus->setText("Send cancelled: " + reason);
        resetOutgoing();
    }

    QString incomingKey(const QString &sender, const QString &id) const {
        return sender + '\t' + id;
    }

    void acknowledge(const QString &sender, const QString &id, bool ok, const QString &detail) {
        sendRecord("FACK\t" + sender.toUtf8() + '\t' + id.toUtf8() +
                   (ok ? "\tOK\t" : "\tERROR\t") + detail.left(256).toUtf8().toBase64());
    }

    void clearIncoming(const QString &reason, bool notify) {
        const auto keys = incomingActivity.keys();
        for (const auto &key : keys) {
            auto fields = key.split('\t');
            if (notify) acknowledge(fields[0], fields[1], false, reason);
            if (incomingRows.contains(key)) incomingRows[key]->setText(3, reason);
        }
        incomingActivity.clear();
        receiver->clear();
        updateButtons();
    }

    void connectToServer() {
        if (socket.state() != QAbstractSocket::UnconnectedState) {
            cancelOutgoing("disconnect");
            clearIncoming("Disconnected", false);
            socket.abort();
            return;
        }
        registered = false;
        pending.clear();
        socket.connectToHost(host->text(), quint16(port->value()));
        append("Connecting to " + host->text() + ":" + QString::number(port->value()));
    }

    void joinRoom() {
        if (!registered) return;
        cancelOutgoing("room change");
        clearIncoming("Room changed", true);
        sendRecord("JOIN\t" + room->text().toUtf8());
    }

    void sendMessage() {
        if (!registered || message->text().isEmpty()) return;
        QByteArray text = message->text().toUtf8();
        if (text.size() > 16384) { append("Message limit is 16 KiB."); return; }
        if (sendRecord("SAY\t" + text.toBase64())) message->clear();
    }

    void sendFile(const QString &path) {
        if (!registered || !outgoingId.isEmpty()) return;
        QString error;
        if (!FileTransfer::inspectFile(path, outgoingInfo, error)) { append(error); return; }
        outgoing.reset(new QFile(path));
        if (!outgoing->open(QIODevice::ReadOnly)) {
            append("Cannot open file: " + outgoing->errorString()); outgoing.reset(); return;
        }
        outgoingId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        queuedBytes = 0; sequence = 0; outgoingEnded = false;
        acknowledgers.clear(); expectedReceipts = 0;
        sendProgress->setValue(0);
        transferStatus->setText("Waiting for receivers: " + outgoingInfo.name);
        updateButtons();
        QByteArray record = "FBEGIN\t" + outgoingId.toUtf8() + '\t' + outgoingInfo.name.toUtf8().toBase64() +
                '\t' + QByteArray::number(outgoingInfo.size) + '\t' + outgoingInfo.sha256;
        if (!sendRecord(record)) { cancelOutgoing("connection or send queue failure"); return; }
        append("Preparing file " + outgoingInfo.name + " (SHA-256 " + QString::fromLatin1(outgoingInfo.sha256) + ")");
        receiptDeadline.start();
    }

    void sendNextChunk() {
        if (!outgoing || outgoingEnded) { pump.stop(); return; }
        if (socket.bytesToWrite() > 256 * 1024) return;
        if (queuedBytes == outgoingInfo.size) {
            if (outgoing->size() != outgoingInfo.size) { cancelOutgoing("file size changed during transfer"); return; }
            if (!sendRecord("FEND\t" + outgoingId.toUtf8())) { cancelOutgoing("could not send end record"); return; }
            outgoingEnded = true;
            sendProgress->setValue(100);
            outgoing.reset(); pump.stop(); receiptDeadline.start();
            transferStatus->setText("Queued 100%; waiting for receiver save / SHA-256 receipts");
            append("File queued: " + outgoingInfo.name + "; waiting for receiver verification.");
            return;
        }
        QByteArray data = outgoing->read(qMin<qint64>(FileTransfer::ChunkSize, outgoingInfo.size - queuedBytes));
        if (data.isEmpty() || outgoing->error() != QFileDevice::NoError) {
            cancelOutgoing("source file read failed or became shorter"); return;
        }
        if (!sendRecord("FDATA\t" + outgoingId.toUtf8() + '\t' + QByteArray::number(sequence) + '\t' + data.toBase64())) {
            cancelOutgoing("could not queue file chunk"); return;
        }
        ++sequence; queuedBytes += data.size(); receiptDeadline.start();
        int percent = outgoingInfo.size ? int(100 * queuedBytes / outgoingInfo.size) : 100;
        sendProgress->setValue(percent);
        transferStatus->setText(QString("Queued %1 / %2 bytes; receiver not confirmed yet").arg(queuedBytes).arg(outgoingInfo.size));
    }

    void receiveLegacyFile(const QList<QByteArray> &fields) {
        if (fields.size() != 5) return;
        QString sender = QString::fromUtf8(fields[1]);
        if (sender == name->text()) return;
        QString error;
        QString path = FileTransfer::saveFile(fields[3], fields[4], receiveDirectory, error);
        append(path.isEmpty() ? error : "Received file from " + sender + " -> " + path + " (legacy, no SHA-256 receipt)");
    }

    void receiveChunkRecord(const QList<QByteArray> &fields) {
        const QByteArray command = fields[0];
        int required = command == "FBEGIN" ? 7 : command == "FDATA" ? 6 : 4;
        if (fields.size() != required) { append("Invalid incoming transfer record"); return; }
        const QString sender = QString::fromUtf8(fields[1]), id = QString::fromLatin1(fields[3]);
        const QString key = incomingKey(sender, id);
        QString error;
        if (command == "FBEGIN") {
            bool numberOk = false;
            qint64 total = fields[5].toLongLong(&numberOk);
            if (!numberOk || !receiver->begin(sender, id, fields[4], total, fields[6], error)) {
                const QString reason = error.isEmpty() ? "Invalid total size" : error;
                append("Incoming file rejected: " + reason);
                acknowledge(sender, id, false, reason); return;
            }
            if (transferList->topLevelItemCount() >= 100 && incomingActivity.isEmpty()) {
                transferList->clear(); incomingRows.clear();
            }
            auto item = new QTreeWidgetItem(transferList);
            item->setText(0, sender); item->setText(1, receiver->progress(sender, id).name);
            item->setText(2, QString("0 / %1").arg(total)); item->setText(3, "Receiving");
            incomingRows.insert(key, item);
            incomingActivity.insert(key, QDateTime::currentMSecsSinceEpoch());
            updateButtons();
        } else if (command == "FDATA") {
            bool sequenceOk = false;
            int next = fields[4].toInt(&sequenceOk);
            if (!sequenceOk || !receiver->chunk(sender, id, next, fields[5], error)) {
                receiver->cancel(sender, id); incomingActivity.remove(key);
                if (incomingRows.contains(key)) incomingRows[key]->setText(3, "Rejected: " + error);
                acknowledge(sender, id, false, error.isEmpty() ? "Invalid chunk sequence" : error);
                updateButtons(); return;
            }
            auto progress = receiver->progress(sender, id);
            if (incomingRows.contains(key)) incomingRows[key]->setText(2, QString("%1 / %2").arg(progress.received).arg(progress.total));
            incomingActivity[key] = QDateTime::currentMSecsSinceEpoch();
        } else if (command == "FEND") {
            QString path = receiver->finish(sender, id, error);
            incomingActivity.remove(key);
            bool ok = !path.isEmpty();
            if (incomingRows.contains(key)) incomingRows[key]->setText(3, ok ? "Saved; SHA-256 verified" : "Rejected: " + error);
            acknowledge(sender, id, ok, ok ? "Saved; SHA-256 verified" : error);
            if (ok) {
                append("Received file from " + sender + " -> " + path + " (SHA-256 verified)");
                receivedVerified = true; maybeFinishTest();
            } else append("File rejected: " + error);
            updateButtons();
        } else if (command == "FCANCEL") {
            if (!incomingActivity.contains(key)) return; // A committed file is not rolled back.
            receiver->cancel(sender, id); incomingActivity.remove(key);
            if (incomingRows.contains(key)) incomingRows[key]->setText(3, "Cancelled");
            append("Incoming transfer cancelled by " + sender);
            updateButtons();
        }
    }

    bool handleTransferRecord(const QList<QByteArray> &fields) {
        const QByteArray command = fields[0];
        if (command == "FBEGIN" || command == "FDATA" || command == "FEND" || command == "FCANCEL") {
            receiveChunkRecord(fields); return true;
        }
        if (command == "FREADY" && fields.size() == 3 && fields[1] == outgoingId.toUtf8()) {
            bool ok = false; int count = fields[2].toInt(&ok);
            if (!ok || count < 1 || count > 31) { cancelOutgoing("invalid recipient count"); return true; }
            expectedReceipts = count;
            append(QString("Sending to %1 receiver(s)").arg(count));
            pump.start(); receiptDeadline.start(); return true;
        }
        if (command == "FACK" && fields.size() == 6) {
            if (outgoingId.isEmpty() || fields[3] != outgoingId.toUtf8()) return true;
            QString peer = QString::fromUtf8(fields[1]);
            QString detail = QString::fromUtf8(QByteArray::fromBase64(fields[5]));
            if (fields[4] != "OK") { cancelOutgoing("receiver " + peer + " failed: " + detail, false); return true; }
            if (acknowledgers.contains(peer)) return true;
            acknowledgers.insert(peer);
            append("Receiver " + peer + " verified SHA-256: " + detail);
            transferStatus->setText(QString("Saved and verified by %1 / %2 receiver(s)").arg(acknowledgers.size()).arg(expectedReceipts));
            if (peer == "bob") senderVerified = true;
            receiptDeadline.start(); return true;
        }
        if (command == "FDONE" && fields.size() == 2 && !outgoingId.isEmpty() && fields[1] == outgoingId.toUtf8()) {
            if (!outgoingEnded || expectedReceipts < 1 || acknowledgers.size() != expectedReceipts) {
                cancelOutgoing("incomplete receiver receipts"); return true;
            }
            append("Transfer complete: all receivers saved and verified SHA-256.");
            transferStatus->setText("Transfer complete: all receivers saved and verified SHA-256");
            sendProgress->setValue(100); resetOutgoing(); maybeFinishTest(); return true;
        }
        if (command == "FERROR" && fields.size() == 3) {
            if (!outgoingId.isEmpty() && fields[1] == outgoingId.toUtf8()) cancelOutgoing(QString::fromUtf8(fields[2]), false);
            else append("Transfer error: " + QString::fromUtf8(fields[2]));
            return true;
        }
        return command == "FCANCELLED";
    }

    void handleRecord(const QByteArray &record) {
        auto fields = record.split('\t');
        if (fields.isEmpty() || handleTransferRecord(fields)) return;
        if (fields[0] == "CHAT" && fields.size() == 4) {
            append("[" + QString::fromUtf8(fields[2]) + "] " + QString::fromUtf8(fields[1]) + ": " +
                   QString::fromUtf8(QByteArray::fromBase64(fields[3])));
            maybeFinishTest();
        } else if (fields[0] == "FILE") receiveLegacyFile(fields);
        else {
            append(QString::fromUtf8(record).replace('\t', ' '));
            if (record.startsWith("OK\tRegistered")) {
                registered = true; updateButtons(); joinRoom();
            }
            if (!testDirectory.isEmpty() && record.startsWith("OK\tJoined") && !testSent) {
                testSent = true;
                QTimer::singleShot(testName == "alice" ? 1000 : 600, this, [this] {
                    message->setText("Hello from " + testName + QString::fromUtf8(" 한글")); sendMessage();
                    if (testName == "alice") {
                        QString path = QDir(testDirectory).filePath("sample.bin");
                        QFile fixture(path);
                        QByteArray data(128 * 1024, '\0');
                        for (int i = 0; i < data.size(); ++i) data[i] = char(i % 256);
                        if (fixture.open(QIODevice::WriteOnly) && fixture.write(data) == data.size()) {
                            fixture.close(); sendFile(path);
                        }
                    }
                });
            }
        }
    }

    void maybeFinishTest() {
        if (testDirectory.isEmpty() || testClosing) return;
        bool chatOk = transcript.join('\n').contains("Hello from alice") && transcript.join('\n').contains("Hello from bob");
        bool fileOk = testName == "alice" ? senderVerified && outgoingId.isEmpty() : receivedVerified;
        if (chatOk && fileOk) {
            testClosing = true;
            QTimer::singleShot(400, this, [this] { finishTest(true); });
        }
    }

    void finishTest(bool success) {
        grab().save(QDir(testDirectory).filePath(testName + ".png"));
        QFile result(QDir(testDirectory).filePath(testName + ".txt"));
        if (result.open(QIODevice::WriteOnly)) result.write(transcript.join('\n').toUtf8());
        qApp->exit(success ? 0 : 1);
    }

public:
    ~Messenger() override {
        QObject::disconnect(&socket, nullptr, this, nullptr);
        pump.stop(); receiptDeadline.stop(); incomingWatch.stop();
        receiver->clear(); socket.abort();
    }

    Messenger() {
        setWindowTitle("Lab3 Room Messenger — verified file transfer"); resize(1040, 850);
        auto layout = new QVBoxLayout(this);
        auto connection = new QHBoxLayout;
        host = new QLineEdit("127.0.0.1");
        port = new QSpinBox; port->setRange(1, 65535); port->setValue(9000);
        name = new QLineEdit("student");
        connectButton = new QPushButton("Connect / Register");
        connection->addWidget(new QLabel("Host")); connection->addWidget(host);
        connection->addWidget(new QLabel("Port")); connection->addWidget(port);
        connection->addWidget(new QLabel("Name")); connection->addWidget(name); connection->addWidget(connectButton);
        layout->addLayout(connection);
        auto rooms = new QHBoxLayout;
        room = new QLineEdit("lobby"); joinButton = new QPushButton("Create / Join room");
        auto listRooms = new QPushButton("List rooms"); auto listUsers = new QPushButton("Room users");
        rooms->addWidget(new QLabel("Room")); rooms->addWidget(room); rooms->addWidget(joinButton);
        rooms->addWidget(listRooms); rooms->addWidget(listUsers); layout->addLayout(rooms);
        log = new QPlainTextEdit; log->setReadOnly(true); log->setMaximumBlockCount(500); layout->addWidget(log, 2);
        auto sending = new QHBoxLayout;
        message = new QLineEdit; message->setPlaceholderText("Write a message to this room");
        sendButton = new QPushButton("Send"); fileButton = new QPushButton("Send file");
        sending->addWidget(message); sending->addWidget(sendButton); sending->addWidget(fileButton); layout->addLayout(sending);
        auto transfer = new QHBoxLayout;
        sendProgress = new QProgressBar; sendProgress->setRange(0, 100); sendProgress->setValue(0);
        cancelButton = new QPushButton("Cancel send");
        transfer->addWidget(new QLabel("Send queue")); transfer->addWidget(sendProgress); transfer->addWidget(cancelButton);
        layout->addLayout(transfer);
        transferStatus = new QLabel("No active send. File limit: 256 KiB; SHA-256 checked before save.");
        transferStatus->setWordWrap(true); layout->addWidget(transferStatus);
        transferList = new QTreeWidget;
        transferList->setHeaderLabels({"Sender", "File", "Received bytes", "Result"});
        transferList->setRootIsDecorated(false); transferList->setMinimumHeight(130);
        transferList->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        transferList->header()->setStretchLastSection(true); layout->addWidget(transferList, 1);
        receiveDirectory = QDir(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)).filePath("lab3-received");
        receiver.reset(new FileTransfer::Receiver(receiveDirectory));
        auto folders = new QHBoxLayout;
        folderLabel = new QLabel("Received files: " + receiveDirectory); folderLabel->setWordWrap(true);
        folderButton = new QPushButton("Receive folder…");
        folders->addWidget(folderLabel, 1); folders->addWidget(folderButton); layout->addLayout(folders);
        pump.setInterval(0); receiptDeadline.setInterval(15000); receiptDeadline.setSingleShot(true);
        incomingWatch.setInterval(1000); incomingWatch.start();
        connect(&pump, &QTimer::timeout, this, [this] { sendNextChunk(); });
        connect(&receiptDeadline, &QTimer::timeout, this, [this] { cancelOutgoing("receiver / network timeout"); });
        connect(&incomingWatch, &QTimer::timeout, this, [this] {
            const auto keys = incomingActivity.keys();
            for (const auto &key : keys) {
                if (QDateTime::currentMSecsSinceEpoch() - incomingActivity.value(key) < 15000) continue;
                auto fields = key.split('\t');
                receiver->cancel(fields[0], fields[1]); incomingActivity.remove(key);
                if (incomingRows.contains(key)) incomingRows[key]->setText(3, "Timed out");
                acknowledge(fields[0], fields[1], false, "Receive timeout");
            }
            updateButtons();
        });
        connect(connectButton, &QPushButton::clicked, this, [this] { connectToServer(); });
        connect(joinButton, &QPushButton::clicked, this, [this] { joinRoom(); });
        connect(listRooms, &QPushButton::clicked, this, [this] { sendRecord("ROOMS"); });
        connect(listUsers, &QPushButton::clicked, this, [this] { sendRecord("USERS"); });
        connect(sendButton, &QPushButton::clicked, this, [this] { sendMessage(); });
        connect(message, &QLineEdit::returnPressed, this, [this] { sendMessage(); });
        connect(fileButton, &QPushButton::clicked, this, [this] {
            QString path = QFileDialog::getOpenFileName(this, "Send a file to this room");
            if (!path.isEmpty()) sendFile(path);
        });
        connect(cancelButton, &QPushButton::clicked, this, [this] { cancelOutgoing("user requested cancellation"); });
        connect(folderButton, &QPushButton::clicked, this, [this] {
            QString directory = QFileDialog::getExistingDirectory(this, "Choose receive folder", receiveDirectory);
            if (directory.isEmpty()) return;
            receiveDirectory = directory; receiver->setDirectory(directory);
            folderLabel->setText("Received files: " + directory);
        });
        connect(&socket, &QTcpSocket::connected, this, [this] {
            append("Connected."); updateButtons(); sendRecord("REGISTER\t" + name->text().toUtf8());
        });
        connect(&socket, &QTcpSocket::disconnected, this, [this] {
            registered = false; pending.clear();
            cancelOutgoing("disconnected", false); clearIncoming("Disconnected", false);
            updateButtons(); append("Disconnected.");
        });
        connect(&socket, &QAbstractSocket::errorOccurred, this,
                [this](QAbstractSocket::SocketError) { append("Network: " + socket.errorString()); });
        connect(&socket, &QTcpSocket::readyRead, this, [this] {
            pending += socket.readAll();
            int newline;
            while ((newline = pending.indexOf('\n')) >= 0) {
                QByteArray record = pending.left(newline); pending.remove(0, newline + 1);
                if (record.size() > 360 * 1024) { socket.abort(); return; }
                handleRecord(record);
            }
            if (pending.size() > 360 * 1024) { append("Incoming frame exceeded limit."); socket.abort(); }
        });
        updateButtons();
    }

    void startTest(const QString &user, const QString &directory, int testPort) {
        testDirectory = directory; testName = user;
        receiveDirectory = QDir(directory).filePath(user + "-received"); receiver->setDirectory(receiveDirectory);
        folderLabel->setText("Received files: " + receiveDirectory);
        name->setText(user); room->setText("study"); port->setValue(testPort);
        QTimer::singleShot(0, this, [this] { connectToServer(); });
        QTimer::singleShot(5000, this, [this] { if (!testClosing) finishTest(false); });
    }
};

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    Messenger window;
    window.show();
    const auto args = app.arguments();
    if (args.size() == 5 && args[1] == "--self-test") window.startTest(args[2], args[3], args[4].toInt());
    return app.exec();
}
