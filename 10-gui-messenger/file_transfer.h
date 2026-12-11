#ifndef LAB3_FILE_TRANSFER_H
#define LAB3_FILE_TRANSFER_H

#include <QByteArray>
#include <QString>
#include <memory>

// 김시현의 GUI와 임채민의 파일 모듈이 공유하는 소켓/UI 독립 인터페이스.
namespace FileTransfer {
constexpr qint64 MaximumFileSize = 256 * 1024;
constexpr int ChunkSize = 32768;

struct Descriptor {
    QString name;
    qint64 size = 0;
    QByteArray sha256;
};

struct Progress {
    QString name;
    qint64 received = 0;
    qint64 total = 0;
};

// Protocol 1 remains available for the CLI and the original exercise tests.
QByteArray encodeFile(const QString &path, QString &error);
QString saveFile(const QByteArray &encodedName, const QByteArray &encodedData,
                 const QString &directory, QString &error);
bool inspectFile(const QString &path, Descriptor &info, QString &error);

// A transfer is committed only after its byte count and SHA-256 both match.
// Cancellation, invalid chunks and destruction discard uncommitted files.
class Receiver {
public:
    explicit Receiver(const QString &directory);
    ~Receiver();
    Receiver(const Receiver &) = delete;
    Receiver &operator=(const Receiver &) = delete;

    bool begin(const QString &sender, const QString &id, const QByteArray &name64,
               qint64 total, const QByteArray &sha256, QString &error);
    bool chunk(const QString &sender, const QString &id, int sequence,
               const QByteArray &data64, QString &error);
    QString finish(const QString &sender, const QString &id, QString &error);
    Progress progress(const QString &sender, const QString &id) const;
    void cancel(const QString &sender, const QString &id);
    void cancelSender(const QString &sender);
    void clear();
    void setDirectory(const QString &directory);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
#endif
