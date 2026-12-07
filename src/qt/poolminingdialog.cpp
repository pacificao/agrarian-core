// Distributed under the MIT software license, see the accompanying file COPYING.

#include "poolminingdialog.h"
#include "pooldestination.h"

#include "addresstablemodel.h"
#include "base58.h"
#include "chainparams.h"
#include "util.h"
#include "walletmodel.h"

#include <QCoreApplication>
#include <QCheckBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QTextDocument>
#include <QThread>
#include "poolthermalpolicy.h"

#include <algorithm>

namespace {
constexpr auto addressSetting = "poolMining/payoutAddress";
constexpr auto threadSetting = "poolMining/cpuThreads";
constexpr auto cpuLimitSetting = "poolMining/cpuTemperatureLimit";
constexpr auto gpuLimitSetting = "poolMining/gpuTemperatureLimit";
constexpr auto fallbackSetting = "poolMining/unmonitoredLowLoad";
constexpr auto proxySetting = "poolMining/windowsTemperatureProxy";
}

PoolMiningDialog::PoolMiningDialog(QWidget* parent) : QDialog(parent),
    process(new QProcess(this)), gpuProcess(new QProcess(this)),
    cpuChoice(new QCheckBox(tr("CPU"), this)), gpuChoice(new QCheckBox(tr("GPU"), this)),
    threadCount(new QSpinBox(this)),
    cpuLimit(new QSpinBox(this)), gpuLimit(new QSpinBox(this)),
    unmonitored(new QCheckBox(tr("Allow low-load mining if a temperature sensor is unavailable"), this)),
    windowsProxy(new QCheckBox(tr("Use Windows system temperature as a CPU estimate"), this)),
    windowsProxyOverride(new QCheckBox(tr("Override the one-thread limit for this run"), this)),
    disableCpuThermal(new QCheckBox(tr("Disable CPU Thermal Guard for this run"), this)),
    disableGpuThermal(new QCheckBox(tr("Disable GPU Thermal Guard for this run"), this)),
    cpuThermal(new QLabel(this)), gpuThermal(new QLabel(this)),
    cpuHashrate(new QLabel(tr("Not running"), this)), gpuHashrate(new QLabel(tr("Not running"), this)),
    status(new QLabel(this)), payoutAddress(new QLineEdit(this)),
    resetPayout(new QPushButton(tr("Use wallet address"), this)),
    start(new QPushButton(tr("&Start pool mining"), this)),
    stop(new QPushButton(tr("S&top mining"), this)), output(new QPlainTextEdit(this))
{
    setWindowTitle(tr("All The Acronyms · Pool mining"));
    auto* description = new QLabel(tr("Mine AGR to your wallet or enter another AGR address. Mining uses power and produces heat. Pool payouts are not guaranteed."), this);
    description->setWordWrap(true);
    auto* support = new QLabel(firstPartyPreview()
        ? tr("Test mode. Closing this panel does not stop mining. Reopen it to stop, or close the main wallet window.")
        : tr("Closing this panel does not stop mining. Reopen it to stop, or close the main wallet window."), this);
    support->setWordWrap(true);

    payoutAddress->setObjectName(QStringLiteral("poolPayoutAddress"));
    payoutAddress->setMaxLength(128);
    payoutAddress->setPlaceholderText(tr("Wallet address created when you start mining"));
    payoutAddress->setToolTip(tr("Leave blank to use your wallet. A custom address applies to this wallet session only. Stop mining before changing it."));
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    output->setReadOnly(true);
    output->setMaximumBlockCount(200);
    // Set both colors locally: the shared theme only styles the editor's
    // background, so some desktop palettes otherwise render pale text.
    output->setObjectName(QStringLiteral("poolMiningLog"));
    output->setStyleSheet(QStringLiteral(
        "QPlainTextEdit#poolMiningLog { background-color: #111827; color: #f3f4f6;"
        " selection-background-color: #1d4ed8; selection-color: #ffffff; }"));

    auto* form = new QFormLayout(this);
    form->addRow(description);
    form->addRow(tr("Pool:"), new QLabel(poolEndpoint(), this));
    cpuChoice->setObjectName(QStringLiteral("mineWithCpu"));
    gpuChoice->setObjectName(QStringLiteral("mineWithGpu"));
    cpuChoice->setChecked(true);
    auto* modes = new QHBoxLayout();
    modes->addWidget(cpuChoice);
    modes->addWidget(gpuChoice);
    modes->addStretch();
    form->addRow(tr("Mine with:"), modes);
    threadCount->setObjectName(QStringLiteral("poolCpuThreads"));
    threadCount->setRange(1, std::clamp(QThread::idealThreadCount(), 1, pooldestination::kMaxCpuThreads));
    threadCount->setValue(QSettings().value(threadSetting, 1).toInt());
    form->addRow(tr("CPU &threads:"), threadCount);
    form->addRow(tr("CPU local hashrate:"), cpuHashrate);
    form->addRow(tr("GPU local hashrate:"), gpuHashrate);
    cpuLimit->setObjectName(QStringLiteral("poolCpuTemperatureLimit"));
    gpuLimit->setObjectName(QStringLiteral("poolGpuTemperatureLimit"));
    cpuLimit->setRange(poolthermal::kCpuMin, poolthermal::kCpuMax);
    gpuLimit->setRange(poolthermal::kGpuMin, poolthermal::kGpuMax);
    cpuLimit->setSuffix(tr(" °C"));
    gpuLimit->setSuffix(tr(" °C"));
    cpuLimit->setValue(QSettings().value(cpuLimitSetting, poolthermal::kCpuDefault).toInt());
    gpuLimit->setValue(QSettings().value(gpuLimitSetting, poolthermal::kGpuDefault).toInt());
    cpuThermal->setText(tr("Not running"));
    gpuThermal->setText(tr("Not running"));
    form->addRow(tr("CPU temperature limit:"), cpuLimit);
    form->addRow(tr("GPU core limit:"), gpuLimit);
    const auto thermalHint = tr("Thermal Guard reduces mining near the limit and pauses when too warm. Without a supported sensor it pauses by default. GPU hotspot, when available, is checked separately at 10 °C above the core target.");
    auto* thermalHelp = new QLabel(thermalHint, this);
    thermalHelp->setWordWrap(true);
    form->addRow(thermalHelp);
    unmonitored->setObjectName(QStringLiteral("poolUnmonitoredLowLoad"));
    unmonitored->setChecked(QSettings().value(fallbackSetting, false).toBool());
    unmonitored->setToolTip(tr("Lower load is not temperature protection. Enable only if you can monitor cooling yourself."));
    form->addRow(unmonitored);
#ifdef Q_OS_WIN
    windowsProxy->setObjectName(QStringLiteral("poolWindowsTemperatureProxy"));
    windowsProxy->setChecked(QSettings().value(proxySetting, false).toBool());
    windowsProxy->setToolTip(tr("Not a CPU temperature reading. Defaults to one thread at low load, using a target of 60 °C or 10 °C below your CPU limit, whichever is lower. Mining pauses if the estimate is unavailable."));
    form->addRow(windowsProxy);
    windowsProxyOverride->setObjectName(QStringLiteral("poolWindowsProxyOverride"));
    windowsProxyOverride->setToolTip(tr("Allows the selected CPU thread count while the system estimate is cool. Thermal Guard still throttles or pauses based on that estimate, not actual CPU temperature. Monitor CPU temperature independently."));
    form->addRow(windowsProxyOverride);
#else
    windowsProxy->hide();
    windowsProxyOverride->hide();
#endif
    disableCpuThermal->setObjectName(QStringLiteral("disableCpuThermalGuard"));
    disableGpuThermal->setObjectName(QStringLiteral("disableGpuThermalGuard"));
    const auto disableHint = tr("The wallet will not check temperatures, throttle, or pause this device for heat. Operating-system, driver, and hardware limits still apply.");
    disableCpuThermal->setToolTip(disableHint);
    disableGpuThermal->setToolTip(disableHint);
    form->addRow(disableCpuThermal);
    form->addRow(disableGpuThermal);
    form->addRow(tr("CPU Thermal Guard:"), cpuThermal);
    form->addRow(tr("GPU Thermal Guard:"), gpuThermal);
    auto* payoutRow = new QHBoxLayout();
    payoutRow->addWidget(payoutAddress, 1);
    payoutRow->addWidget(resetPayout);
    auto* payoutLabel = new QLabel(tr("Payout &address:"), this);
    payoutLabel->setBuddy(payoutAddress);
    form->addRow(payoutLabel, payoutRow);
    form->addRow(support);
    form->addRow(start, stop);
    form->addRow(status);
    form->addRow(output);
    resize(620, 635);

    start->setAutoDefault(false);
    stop->setAutoDefault(false);
    stop->setObjectName(QStringLiteral("poolStopMining"));
    resetPayout->setAutoDefault(false);
    connect(start, &QPushButton::clicked, this, &PoolMiningDialog::startMining);
    connect(stop, &QPushButton::clicked, this, &PoolMiningDialog::stopMining);
    connect(resetPayout, &QPushButton::clicked, this, &PoolMiningDialog::useWalletAddress);
    connect(cpuChoice, &QCheckBox::toggled, this, &PoolMiningDialog::updateControls);
    connect(gpuChoice, &QCheckBox::toggled, this, &PoolMiningDialog::updateControls);
    connect(windowsProxy, &QCheckBox::toggled, this, [this](bool checked) {
        if (!checked) windowsProxyOverride->setChecked(false);
        updateControls();
    });
    connect(disableCpuThermal, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked) windowsProxyOverride->setChecked(false);
        updateControls();
    });
    connect(disableGpuThermal, &QCheckBox::toggled, this, &PoolMiningDialog::updateControls);
    attachWorker(process, false);
    attachWorker(gpuProcess, true);
    updateControls();
}

PoolMiningDialog::~PoolMiningDialog()
{
    stopMining();
}

void PoolMiningDialog::setWallet(WalletModel* model)
{
    if (wallet != model) {
        stopMining();
        wallet = model;
        useWalletAddress();
    }
    if (!isMining()) {
        status->setText(QFileInfo(minerPath()).isExecutable()
            ? tr("Ready. Mining will only start when you click Start.")
            : tr("This package does not include the required mining worker."));
    }
    updateControls();
}

void PoolMiningDialog::useWalletAddress()
{
    const QString saved = QSettings().value(addressSetting).toString();
    payoutAddress->setText(wallet && wallet->ownsSpendableAddress(saved) ? saved : QString());
}

bool PoolMiningDialog::validPayoutAddress(const QString& address)
{
    return CBitcoinAddress(address.toStdString()).IsValid();
}

bool PoolMiningDialog::isMining() const
{
    return process->state() != QProcess::NotRunning || gpuProcess->state() != QProcess::NotRunning;
}

QString PoolMiningDialog::minerPath() const
{
#ifdef Q_OS_WIN
    constexpr auto executable = "agrarian-pool-worker.exe";
#else
    constexpr auto executable = "agrarian-pool-worker";
#endif
    return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("miners/") + executable);
}

QString PoolMiningDialog::kernelPath() const
{
    return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("miners/quark-screen.cl"));
}

bool PoolMiningDialog::firstPartyPreview()
{
    return Params().NetworkID() == CBaseChainParams::REGTEST &&
           GetBoolArg("-regtestfirstpartypoolminer", false) && !poolEndpoint().isEmpty();
}

QStringList PoolMiningDialog::firstPartyArguments(const QString& payout, bool gpu, const QString& kernel, int threads)
{
    if (gpu && kernel.isEmpty()) return {};
    if (Params().NetworkID() == CBaseChainParams::MAIN)
        return gpu ? QStringList{"--pool-gpu", payout, kernel} : QStringList{"--pool-cpu", payout, QString::number(threads)};
    if (!firstPartyPreview()) return {};
    QStringList args{gpu ? "--regtest-opencl" : "--regtest-loopback",
                     QString::number(GetArg("-regtestpoolminingport", int64_t{0})), payout};
    args << (gpu ? kernel : QString::number(threads));
    return args;
}

QString PoolMiningDialog::poolEndpoint()
{
    if (Params().NetworkID() == CBaseChainParams::MAIN)
        return QStringLiteral("stratum+tls://%1:%2").arg(QString::fromLatin1(pooldestination::kHost))
            .arg(pooldestination::kTlsPort);
    if (Params().NetworkID() != CBaseChainParams::REGTEST) return {};
    // Installed wallet lifecycle tests can use a disposable local pool.
    // This cannot redirect the mainnet wallet or use an external hostname.
    const int64_t port = GetArg("-regtestpoolminingport", int64_t{0});
    return port > 0 && port <= 65535
        ? QStringLiteral("stratum+tcp://127.0.0.1:%1").arg(port) : QString();
}

void PoolMiningDialog::startMining()
{
    if (!wallet || isMining() || poolEndpoint().isEmpty() ||
        (Params().NetworkID() != CBaseChainParams::MAIN && !firstPartyPreview()))
        return;
    const QPointer<WalletModel> startingWallet(wallet);
    if (GetBoolArg("-gen", false)) {
        status->setText(tr("Stop solo mining before starting pool mining."));
        return;
    }
    const QFileInfo miner(minerPath());
    if (!miner.isFile() || !miner.isExecutable() || miner.isSymLink()) {
        status->setText(tr("The required mining worker is unavailable in this package."));
        updateControls();
        return;
    }
    const bool runCpu = cpuChoice->isChecked();
    bool runGpu = gpuChoice->isChecked();
    if (!runCpu && !runGpu) return;
    bool missingGpuKernel = false;
    if (runGpu) {
        const QFileInfo kernel(kernelPath());
        if (!kernel.isFile() || !kernel.isReadable() || kernel.isSymLink()) {
            if (!runCpu) {
                status->setText(tr("The bundled GPU kernel is missing. CPU mining is still available."));
                return;
            }
            missingGpuKernel = true;
            runGpu = false;
        }
    }

    const bool mainnet = Params().NetworkID() == CBaseChainParams::MAIN;
    const bool bypassCpu = mainnet && runCpu && disableCpuThermal->isChecked();
    const bool bypassGpu = mainnet && runGpu && disableGpuThermal->isChecked();
    const bool overrideProxy = mainnet && runCpu && !bypassCpu && windowsProxy->isChecked() && windowsProxyOverride->isChecked();
    if (bypassCpu || bypassGpu) {
        const auto devices = bypassCpu && bypassGpu ? tr("CPU and GPU") : bypassCpu ? tr("CPU") : tr("GPU");
        if (QMessageBox::warning(this, tr("Disable Thermal Guard for this run?"),
                tr("The wallet will not monitor temperature, throttle, or pause the %1 for heat. This can cause overheating, instability, or hardware damage. Use independent temperature monitoring and adequate cooling. Operating-system, driver, and hardware limits still apply.").arg(devices),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    }
    if (overrideProxy && QMessageBox::warning(this, tr("Override CPU low-load limit?"),
            tr("A Windows system temperature estimate can miss CPU overheating. Only continue if you can monitor your CPU temperature separately. Thermal Guard will still pause if the estimate is missing or too warm. This override lasts for this mining run only."),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    if (!wallet || wallet != startingWallet || isMining()) return;

    QSettings settings;
    QString address = payoutAddress->text().trimmed();
    if (!address.isEmpty() && !validPayoutAddress(address)) {
        status->setText(tr("Enter a valid AGR payout address for this network, or use your wallet address. Mining was not started."));
        return;
    }
    if (!address.isEmpty() && !wallet->ownsSpendableAddress(address) &&
        QMessageBox::question(this, tr("Use an external payout address?"),
            tr("Pool payouts will go to %1, which this wallet does not control. Confirm the address before starting.").arg(address),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
    if (!wallet || wallet != startingWallet || isMining()) return;
    if (address.isEmpty()) {
        useWalletAddress();
        address = payoutAddress->text();
        if (address.isEmpty()) {
            address = wallet->getAddressTableModel()->addRow(AddressTableModel::Receive, tr("Pool mining payouts"), QString());
        }
        if (!wallet || wallet != startingWallet || !wallet->ownsSpendableAddress(address)) {
            status->setText(tr("Could not create a payout address controlled by this wallet. Mining was not started."));
            return;
        }
        settings.setValue(addressSetting, address);
    }
    settings.setValue(threadSetting, threadCount->value());
    settings.setValue(cpuLimitSetting, cpuLimit->value());
    settings.setValue(gpuLimitSetting, gpuLimit->value());
    settings.setValue(fallbackSetting, unmonitored->isChecked());
    settings.setValue(proxySetting, windowsProxy->isChecked());
    payoutAddress->setText(address);
    output->clear();
    if (missingGpuKernel) appendWorkerLog(true, tr("The bundled GPU kernel is missing. Starting only the selected CPU worker."));
    if (!runCpu) disableCpuThermal->setChecked(false);
    if (!runGpu) disableGpuThermal->setChecked(false);
    cpuPending.clear();
    gpuPending.clear();
    stopping = false;
    status->setText(tr("Starting selected mining workers…"));
    auto withThermal = [&](QStringList arguments, int limit, bool cpu) {
        // Mainnet is guarded unless the user confirmed a per-device override.
        // Regtest preview uses loopback and does not require real sensors.
        if (mainnet) {
            if (cpu ? bypassCpu : bypassGpu) return arguments << QStringLiteral("--disable-thermal-guard");
            arguments << QStringLiteral("--temperature-limit") << QString::number(limit);
            if (unmonitored->isChecked()) arguments << QStringLiteral("--allow-unmonitored-low-load");
            if (cpu && windowsProxy->isChecked()) arguments << QStringLiteral("--allow-windows-thermal-proxy");
            if (cpu && overrideProxy) arguments << QStringLiteral("--override-windows-proxy-load-cap");
        }
        return arguments;
    };
    if (runCpu) {
        cpuThermal->setText(bypassCpu ? tr("Off for this run") : tr("Waiting for temperature…"));
        if (overrideProxy) appendWorkerLog(false, tr("One-thread limit overridden for this run; monitor CPU temperature separately."));
        process->setWorkingDirectory(miner.absolutePath());
        process->start(miner.absoluteFilePath(), withThermal(firstPartyArguments(address, false, {}, threadCount->value()), cpuLimit->value(), true));
    }
    if (runGpu) {
        gpuThermal->setText(bypassGpu ? tr("Off for this run") : tr("Waiting for temperature…"));
        gpuProcess->setWorkingDirectory(miner.absolutePath());
        gpuProcess->start(miner.absoluteFilePath(), withThermal(firstPartyArguments(address, true, kernelPath()), gpuLimit->value(), false));
    }
    updateControls();
}

void PoolMiningDialog::stopMining()
{
    if (!isMining()) return;
    stopping = true;
    // Workers do not write wallet data and can be stopped even during backoff.
    for (auto* worker : {process, gpuProcess})
        if (worker->state() != QProcess::NotRunning) worker->kill();
    for (auto* worker : {process, gpuProcess}) {
        if (worker->state() != QProcess::NotRunning)
            worker->waitForFinished(1000);
    }
    updateControls();
}

void PoolMiningDialog::updateControls()
{
    const bool running = isMining();
    const bool mainnet = Params().NetworkID() == CBaseChainParams::MAIN;
    const QFileInfo miner(minerPath());
    start->setEnabled(wallet && !running && !poolEndpoint().isEmpty() &&
                      (Params().NetworkID() == CBaseChainParams::MAIN || firstPartyPreview()) &&
                      (cpuChoice->isChecked() || gpuChoice->isChecked()) &&
                      miner.isFile() && miner.isExecutable() && !miner.isSymLink());
    stop->setEnabled(running);
    payoutAddress->setReadOnly(running || !wallet);
    resetPayout->setEnabled(wallet && !running);
    cpuChoice->setEnabled(!running);
    gpuChoice->setEnabled(!running);
    threadCount->setEnabled(!running && cpuChoice->isChecked());
    const bool cpuGuard = cpuChoice->isChecked() && !disableCpuThermal->isChecked();
    const bool gpuGuard = gpuChoice->isChecked() && !disableGpuThermal->isChecked();
    cpuLimit->setEnabled(!running && cpuGuard);
    gpuLimit->setEnabled(!running && gpuGuard);
    unmonitored->setEnabled(!running && (cpuGuard || gpuGuard));
    windowsProxy->setEnabled(!running && cpuGuard);
    windowsProxyOverride->setEnabled(!running && mainnet && cpuGuard && windowsProxy->isChecked());
    disableCpuThermal->setEnabled(!running && mainnet && cpuChoice->isChecked());
    disableGpuThermal->setEnabled(!running && mainnet && gpuChoice->isChecked());
}

void PoolMiningDialog::attachWorker(QProcess* worker, bool gpu)
{
    const auto resetThermal = [this, gpu] {
        (gpu ? gpuThermal : cpuThermal)->setText(tr("Not running"));
        (gpu ? gpuHashrate : cpuHashrate)->setText(tr("Not running"));
        (gpu ? disableGpuThermal : disableCpuThermal)->setChecked(false);
        if (!gpu) windowsProxyOverride->setChecked(false);
    };
    worker->setProcessChannelMode(QProcess::MergedChannels);
    worker->setStandardInputFile(QProcess::nullDevice());
    connect(worker, &QProcess::readyReadStandardOutput, this, [this, worker, gpu] { readOutput(worker, gpu); });
    connect(worker, &QProcess::stateChanged, this, [this] { updateControls(); });
    connect(worker, &QProcess::started, this, [this, gpu] {
        appendWorkerLog(gpu, tr("Worker started."));
        status->setText(gpu ? tr("GPU worker started; connecting to the pool…") : tr("CPU worker started; connecting to the pool…"));
    });
    connect(worker, &QProcess::errorOccurred, this, [this, worker, gpu, resetThermal](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            resetThermal();
            appendWorkerLog(gpu, tr("Could not start: %1").arg(worker->errorString()));
            if (!isMining()) status->setText(tr("Mining could not start. See the log."));
        }
    });
    connect(worker, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, worker, gpu, resetThermal](int code, QProcess::ExitStatus) {
        readOutput(worker, gpu, true);
        resetThermal();
        appendWorkerLog(gpu, stopping ? tr("Worker stopped.") : tr("Worker exited (code %1).").arg(code));
        if (!isMining()) status->setText(stopping ? tr("Mining stopped.") : tr("Mining ended. See the log."));
        updateControls();
    });
}

void PoolMiningDialog::appendWorkerLog(bool gpu, const QString& line)
{
    output->appendPlainText((gpu ? QStringLiteral("[GPU] ") : QStringLiteral("[CPU] ")) + line);
}

void PoolMiningDialog::readOutput(QProcess* worker, bool gpu, bool flush)
{
    static const QRegularExpression colors(QStringLiteral("\\x1b\\[[0-9;]*[A-Za-z]"));
    auto& pending = gpu ? gpuPending : cpuPending;
    pending = (pending + worker->readAllStandardOutput().right(16000)).right(16000);
    if (flush && !pending.endsWith('\n')) pending += '\n';
    while (pending.contains('\n')) {
        const auto end = pending.indexOf('\n');
        auto line = QString::fromLocal8Bit(pending.first(end));
        pending.remove(0, end + 1);
        line.remove(colors);
        line = line.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith(QStringLiteral("HASHRATE ")) || line.startsWith(QStringLiteral("SHARE "))) {
            const auto fields = line.split(QLatin1Char(' '));
            const bool share = fields[0] == QStringLiteral("SHARE");
            if (fields.size() != (share ? 3 : 2)) continue;
            bool valid = false;
            const auto rate = fields.last().toULongLong(&valid);
            if (!valid) continue;
            if (!share) {
                (gpu ? gpuHashrate : cpuHashrate)->setText(tr("%L1 H/s").arg(rate));
            } else if (fields[1] == QStringLiteral("accepted") || fields[1] == QStringLiteral("rejected")) {
                const auto result = fields[1] == QStringLiteral("accepted") ? tr("Share accepted") : tr("Share rejected");
                const auto sample = rate ? tr("%L1 H/s").arg(rate) : tr("measuring");
                appendWorkerLog(gpu, tr("%1 · local rate: %2").arg(result, sample));
            }
            continue;
        }
        if (line.startsWith(QStringLiteral("THERMAL "))) {
            const auto values = line.split(QLatin1Char(' '));
            if (values.size() != 5) continue;
            const bool proxy = values[4] == QStringLiteral("proxy");
            const auto state = values[1];
            QString summary;
            if (state == QStringLiteral("normal")) summary = proxy ? tr("Low load") : tr("Normal");
            else if (state == QStringLiteral("throttling")) summary = tr("Throttling");
            else if (state == QStringLiteral("cooling")) summary = tr("Paused · cooling");
            else if (state == QStringLiteral("unavailable")) summary = tr("Paused · temperature unavailable");
            else if (state == QStringLiteral("low-load")) summary = tr("Low load · temperature unavailable");
            else continue;
            if (values[2] != QStringLiteral("-")) {
                if (proxy) summary += tr(" · System temperature (estimate): %1 °C").arg(values[2]);
                else summary += gpu ? tr(" · Core %1 °C").arg(values[2]) : tr(" · CPU sensor: %1 °C").arg(values[2]);
            }
            if (values[3] != QStringLiteral("-"))
                summary += tr(" · Hotspot %1 °C").arg(values[3]);
            (gpu ? gpuThermal : cpuThermal)->setText(summary);
            continue;
        }
        if (line.startsWith(QStringLiteral("MINING "))) {
            if (line == QStringLiteral("MINING thermal-guard-disabled")) {
                (gpu ? gpuThermal : cpuThermal)->setText(tr("Off for this run"));
                appendWorkerLog(gpu, tr("Thermal Guard is off for this run. Monitor this device's temperature separately."));
                continue;
            }
            const auto parts = line.split(QLatin1Char(' '));
            QString activity;
            if (line == QStringLiteral("MINING awaiting-job")) activity = tr("Connected; waiting for a pool job.");
            else if (line == QStringLiteral("MINING paused")) activity = tr("Hashing paused by Thermal Guard. See the temperature status above.");
            else if (gpu && line == QStringLiteral("MINING hashing")) activity = tr("Hashing pool work.");
            else if (!gpu && parts.size() == 5 && parts[1] == QStringLiteral("hashing")) {
                activity = tr("Hashing pool work with %1 of %2 selected CPU threads.").arg(parts[2], parts[3]);
                if (parts[4] == QStringLiteral("estimate")) {
                    activity += windowsProxyOverride->isChecked()
                        ? tr(" Using a system temperature estimate; one-thread limit overridden.")
                        : tr(" Low-load mode: using a system temperature estimate.");
                } else if (parts[4] == QStringLiteral("unmonitored")) {
                    activity += tr(" Low-load mode: temperature unavailable.");
                }
            }
            if (activity.isEmpty()) continue;
            appendWorkerLog(gpu, activity);
            if (!stopping && isMining()) status->setText(gpu ? tr("GPU: %1").arg(activity) : tr("CPU: %1").arg(activity));
            continue;
        }
        appendWorkerLog(gpu, line);
        if (stopping || !isMining()) continue;
        if (line.startsWith(QStringLiteral("Pool reconnecting in "))) {
            (gpu ? gpuHashrate : cpuHashrate)->setText(tr("Reconnecting"));
            status->setText(gpu ? tr("GPU miner reconnecting to the pool…") : tr("CPU miner reconnecting to the pool…"));
        } else if (line == QStringLiteral("Pool authorized"))
            status->setText(gpu ? tr("GPU miner authorized by the pool.") : tr("CPU miner authorized by the pool."));
    }
}
