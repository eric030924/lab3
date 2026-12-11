#include "file_transfer.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QDebug>
#include <cstdlib>

static int checks = 0;

static void verify(bool ok, const char *label)
{
    if (!ok) qFatal("FAIL %s", label);
    ++checks;
    qInfo("PASS %s", label);
}

static QByteArray digest(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

static QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

static int savedCount(const QString &directory)
{
    return QDir(directory).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot).size();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir temporary;
    verify(temporary.isValid(), "temporary test directory");
    const QString output = temporary.filePath("received");
    const QByteArray name64 = QString::fromUtf8("한글 binary.bin").toUtf8().toBase64();
    FileTransfer::Receiver receiver(output);
    QString error;

    for (int size : {0, 13, int(FileTransfer::MaximumFileSize)}) {
        QByteArray data(size, char(0));
        for (int i = 0; i < size; ++i) data[i] = char(i % 256);
        const QString id = "size-" + QString::number(size);
        verify(receiver.begin("alice", id, name64, size, digest(data), error), "begin size boundary");
        verify(receiver.progress("alice", id).total == size, "incoming total recorded");
        int sequence = 0;
        for (int offset = 0; offset < size; offset += FileTransfer::ChunkSize) {
            QByteArray chunk = data.mid(offset, FileTransfer::ChunkSize);
            verify(receiver.chunk("alice", id, sequence++, chunk.toBase64(), error), "sequential chunk accepted");
        }
        verify(receiver.progress("alice", id).received == size, "received progress reaches exact size");
        const QString saved = receiver.finish("alice", id, error);
        verify(!saved.isEmpty() && readFile(saved) == data, "SHA-256 checked binary file committed");
        verify(receiver.progress("alice", id).name.isEmpty(), "completed transfer removed");
    }
    const int completed = savedCount(output);
    verify(completed == 3, "same original filename preserves all three completed files");

    const QByteArray data("binary\0data\xff\n", 13);
    verify(receiver.begin("alice", "wrong-hash", name64, data.size(), digest("other"), error), "begin mismatched hash fixture");
    verify(receiver.chunk("alice", "wrong-hash", 0, data.toBase64(), error), "receive mismatched hash fixture");
    verify(receiver.finish("alice", "wrong-hash", error).isEmpty() && error.contains("SHA-256"), "checksum mismatch refused");
    verify(savedCount(output) == completed, "checksum mismatch leaves no received or temporary file");

    verify(receiver.begin("alice", "premature", name64, 13, digest(data), error), "begin incomplete fixture");
    verify(receiver.finish("alice", "premature", error).isEmpty(), "premature finish refused");
    verify(savedCount(output) == completed, "premature finish cleans temporary file");

    verify(receiver.begin("alice", "order", name64, 13, digest(data), error), "begin out-of-order fixture");
    verify(!receiver.chunk("alice", "order", 1, data.toBase64(), error), "out-of-order chunk refused");
    verify(receiver.progress("alice", "order").name.isEmpty(), "invalid chunk clears active state");
    verify(savedCount(output) == completed, "out-of-order failure cleans temporary file");

    verify(receiver.begin("alice", "encoding", name64, 13, digest(data), error), "begin invalid encoding fixture");
    verify(!receiver.chunk("alice", "encoding", 0, "not-base64", error), "corrupt base64 refused");
    verify(savedCount(output) == completed, "invalid encoding cleans temporary file");

    verify(receiver.begin("alice", "cancel", name64, 13, digest(data), error), "begin cancellation fixture");
    verify(receiver.chunk("alice", "cancel", 0, data.left(5).toBase64(), error), "receive partial data before cancel");
    receiver.cancel("alice", "cancel");
    verify(receiver.progress("alice", "cancel").name.isEmpty() && savedCount(output) == completed, "cancel removes partial file and state");

    verify(receiver.begin("alice", "duplicate", name64, 13, digest(data), error), "begin duplicate id fixture");
    verify(!receiver.begin("alice", "duplicate", name64, 13, digest(data), error), "duplicate active transfer id refused");
    verify(receiver.chunk("alice", "duplicate", 0, data.toBase64(), error), "duplicate begin does not destroy original transfer");
    const QString first = receiver.finish("alice", "duplicate", error);
    verify(!first.isEmpty() && readFile(first) == data, "original duplicate-id transfer completes");

    verify(!receiver.begin("alice", "bad-name", QByteArray("../escape.bin").toBase64(), 0, digest({}), error), "path traversal filename refused");
    verify(!receiver.begin("alice", "bad-name", QByteArray("bad\\file").toBase64(), 0, digest({}), error), "backslash filename refused");
    verify(!receiver.begin("alice", "bad-name", QByteArray("bad\0file", 8).toBase64(), 0, digest({}), error), "NUL filename refused");
    verify(!receiver.begin("alice", "bad-id!", name64, 0, digest({}), error), "invalid transfer id refused");
    verify(!receiver.begin("alice", "too-big", name64, FileTransfer::MaximumFileSize + 1, digest({}), error), "oversized metadata refused");
    verify(!receiver.begin("alice", "bad-sha", name64, 0, "hash", error), "malformed SHA-256 refused");

    for (int i = 0; i < 8; ++i)
        verify(receiver.begin(i % 2 ? "bob" : "alice", "active-" + QString::number(i), name64, 0, digest({}), error), "concurrent transfer slot accepted");
    verify(!receiver.begin("carol", "ninth", name64, 0, digest({}), error), "ninth simultaneous transfer refused");
    receiver.cancelSender("alice");
    verify(receiver.progress("alice", "active-0").name.isEmpty() && !receiver.progress("bob", "active-1").name.isEmpty(), "sender cancellation preserves other sender state");
    receiver.clear();
    verify(savedCount(output) == completed + 1, "clear removes all uncommitted files");

    const QString changedOutput = temporary.filePath("other-folder");
    receiver.setDirectory(changedOutput);
    verify(receiver.begin("bob", "changed-folder", name64, 0, digest({}), error), "receive directory can change for future transfer");
    const QString changedSaved = receiver.finish("bob", "changed-folder", error);
    verify(!changedSaved.isEmpty() && QFileInfo(changedSaved).absolutePath() == changedOutput, "new transfer uses chosen receive directory");

    const QString source = temporary.filePath(QString::fromUtf8("원본.bin"));
    QFile sourceFile(source);
    verify(sourceFile.open(QIODevice::WriteOnly) && sourceFile.write(data) == data.size(), "create inspect fixture");
    sourceFile.close();
    FileTransfer::Descriptor info;
    verify(FileTransfer::inspectFile(source, info, error) && info.name == QString::fromUtf8("원본.bin") && info.size == data.size() && info.sha256 == digest(data), "inspect calculates real byte count and SHA-256");
    verify(!FileTransfer::inspectFile(temporary.path(), info, error), "directory source refused");
    verify(!FileTransfer::inspectFile(temporary.filePath("absent"), info, error), "missing source refused");
    verify(sourceFile.open(QIODevice::WriteOnly) && sourceFile.resize(FileTransfer::MaximumFileSize + 1), "create oversized inspect fixture");
    sourceFile.close();
    verify(!FileTransfer::inspectFile(source, info, error), "oversized source refused before hashing");
    qInfo("STREAM TRANSFER ALL %d CHECKS PASSED", checks);
    return 0;
}
