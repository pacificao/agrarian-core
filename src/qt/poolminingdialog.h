// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef AGRARIAN_QT_POOLMININGDIALOG_H
#define AGRARIAN_QT_POOLMININGDIALOG_H

#include <QDialog>
#include <QByteArray>
#include <QPointer>
#include <QStringList>

class QLabel;
class QLineEdit;
class QCheckBox;
class QPlainTextEdit;
class QProcess;
class QPushButton;
class QSpinBox;
class WalletModel;

class PoolMiningDialog : public QDialog
{
public:
    explicit PoolMiningDialog(QWidget* parent = nullptr);
    ~PoolMiningDialog() override;

    void setWallet(WalletModel* model);
    void stopMining();
    bool isMining() const;
    static QString poolEndpoint();
    static bool firstPartyPreview();
    static QStringList firstPartyArguments(const QString& payout, bool gpu, const QString& kernel, int threads = 1);
    static bool validPayoutAddress(const QString& address);

private:
    void startMining();
    void useWalletAddress();
    void updateControls();
    void attachWorker(QProcess* worker, bool gpu);
    void readOutput(QProcess* worker, bool gpu, bool flush = false);
    void appendWorkerLog(bool gpu, const QString& line);
    QString minerPath() const;
    QString kernelPath() const;

    QPointer<WalletModel> wallet;
    QProcess* process;
    QProcess* gpuProcess;
    QCheckBox* cpuChoice;
    QCheckBox* gpuChoice;
    QSpinBox* threadCount;
    QSpinBox* cpuLimit;
    QSpinBox* gpuLimit;
    QCheckBox* unmonitored;
    QCheckBox* windowsProxy;
    QCheckBox* windowsProxyOverride;
    QCheckBox* disableCpuThermal;
    QCheckBox* disableGpuThermal;
    QLabel* cpuThermal;
    QLabel* gpuThermal;
    QLabel* cpuHashrate;
    QLabel* gpuHashrate;
    QLabel* status;
    QLineEdit* payoutAddress;
    QPushButton* resetPayout;
    QPushButton* start;
    QPushButton* stop;
    QPlainTextEdit* output;
    QByteArray cpuPending, gpuPending;
    bool stopping{false};
};

#endif
