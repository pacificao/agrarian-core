// Distributed under the MIT software license, see the accompanying file COPYING.

#include "poolminingdialog.h"

#include "base58.h"
#include "chainparams.h"
#include "desktopupdate.h"
#include "util.h"

#include <QPlainTextEdit>
#include <QCheckBox>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTest>

class PoolMiningTests : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void fixedPoolAndNoMinerApi()
    {
        QCOMPARE(PoolMiningDialog::firstPartyArguments("wallet-owned-address", false, {}, 3),
                 (QStringList{"--pool-cpu", "wallet-owned-address", "3"}));
    }

    void testPoolCanOnlyUseLoopbackOnRegtest()
    {
        auto endpoint = [](CBaseChainParams::Network network, const char* port) {
            SelectParams(network);
            mapArgs["-regtestpoolminingport"] = port;
            const auto url = PoolMiningDialog::poolEndpoint();
            mapArgs.erase("-regtestpoolminingport");
            SelectParams(CBaseChainParams::MAIN);
            return url;
        };
        QCOMPARE(endpoint(CBaseChainParams::REGTEST, "12345"), QString("stratum+tcp://127.0.0.1:12345"));
        QVERIFY(endpoint(CBaseChainParams::REGTEST, "65536").isEmpty());
        QVERIFY(endpoint(CBaseChainParams::REGTEST, "https://example.org").isEmpty());
        QVERIFY(endpoint(CBaseChainParams::TESTNET, "12345").isEmpty());
        QCOMPARE(endpoint(CBaseChainParams::MAIN, "12345"), QString("stratum+tls://alltheacronyms.com:3033"));
    }

    void nothingStartsWithoutWalletAndExplicitClick()
    {
        PoolMiningDialog page;
        page.show();
        QVERIFY(!page.isMining());
        for (const auto* button : page.findChildren<QPushButton*>())
            QVERIFY(!button->isEnabled());
        page.close();
        QVERIFY(!page.isMining());
    }

    void miningContinuesWhenPanelClosesAndStopsOnRequest()
    {
#ifdef Q_OS_WIN
        const QString program = qEnvironmentVariable("SystemRoot", "C:\\Windows") + "/System32/ping.exe";
        const QStringList args{"-n", "30", "127.0.0.1"};
#else
        const QString program = QStringLiteral("/bin/sleep");
        const QStringList args{"30"};
#endif
        PoolMiningDialog page;
        page.show();
        const auto workers = page.findChildren<QProcess*>();
        QCOMPARE(workers.size(), 2);
        for (auto* worker : workers) {
            worker->start(program, args);
            QVERIFY(worker->waitForStarted(2000));
        }
        QVERIFY(page.isMining());
        page.reject();
        QVERIFY(!page.isVisible());
        QVERIFY(page.isMining());
        page.show();
        page.close();
        QVERIFY(!page.isVisible());
        QVERIFY(page.isMining());
        page.show();
        auto* stop = page.findChild<QPushButton*>(QStringLiteral("poolStopMining"));
        QVERIFY(stop && stop->isEnabled());
        stop->click();
        QVERIFY(!page.isMining());
    }

    void payoutValidationRejectsWrongNetwork()
    {
        CKeyID keyId;
        const auto mainAddress = QString::fromStdString(CBitcoinAddress(keyId).ToString());
        SelectParams(CBaseChainParams::REGTEST);
        const auto regtestAddress = QString::fromStdString(CBitcoinAddress(keyId).ToString());
        const bool mainOnRegtest = PoolMiningDialog::validPayoutAddress(mainAddress);
        const bool regtestOnRegtest = PoolMiningDialog::validPayoutAddress(regtestAddress);
        SelectParams(CBaseChainParams::MAIN);
        QVERIFY(!mainOnRegtest);
        QVERIFY(regtestOnRegtest);
        QVERIFY(PoolMiningDialog::validPayoutAddress(mainAddress));
        QVERIFY(!PoolMiningDialog::validPayoutAddress(QStringLiteral("not-an-address")));
    }

    void releaseCheckOnlyOffersNewerStableVersionsOnTheOfficialPage()
    {
        const QVersionNumber installed(2, 1, 9);
        auto url = [&](const QByteArray& json) { return desktopupdate::releaseUrl(json, installed); };
        // Older moc preprocessors mistake // in raw string literals for comments.
        QCOMPARE(url("{\"draft\":false,\"prerelease\":false,\"tag_name\":\"v2.1.10\",\"html_url\":\"https://example.invalid/\"}"),
                 QUrl("https://github.com/pacificao/agrarian-core/releases/tag/v2.1.10"));
        QVERIFY(url(R"({"draft":false,"prerelease":false,"tag_name":"v2.1.9"})").isEmpty());
        QVERIFY(url(R"({"draft":false,"prerelease":false,"tag_name":"v2.0.99"})").isEmpty());
        QVERIFY(url(R"({"draft":false,"prerelease":true,"tag_name":"v3.0.0"})").isEmpty());
        QVERIFY(url(R"({"draft":true,"prerelease":false,"tag_name":"v3.0.0"})").isEmpty());
        QVERIFY(url(R"({"tag_name":"v3.0.0"})").isEmpty());
        QVERIFY(url(R"({"draft":false,"prerelease":false,"tag_name":"v3.0.0/../anything"})").isEmpty());
        QVERIFY(url(QByteArray(desktopupdate::maxResponse + 1, ' ')).isEmpty());
        QVERIFY(url("{invalid").isEmpty());
    }

    void miningLogSetsForegroundAndBackground()
    {
        PoolMiningDialog page;
        page.show();
        auto* log = page.findChild<QPlainTextEdit*>(QStringLiteral("poolMiningLog"));
        QVERIFY(log);
        QVERIFY(log->isReadOnly());
        log->ensurePolished();
        QCOMPARE(log->palette().color(QPalette::Base), QColor(QStringLiteral("#111827")));
        QCOMPARE(log->palette().color(QPalette::Text), QColor(QStringLiteral("#f3f4f6")));
    }

    void previewAllowsIndependentCpuAndGpuSelections()
    {
        SelectParams(CBaseChainParams::REGTEST);
        mapArgs["-regtestpoolminingport"] = "16423";
        mapArgs["-regtestfirstpartypoolminer"] = "1";
        bool independent = false;
        QStringList cpuArgs, gpuArgs;
        {
            PoolMiningDialog page;
            page.show();
            auto* cpu = page.findChild<QCheckBox*>(QStringLiteral("mineWithCpu"));
            auto* gpu = page.findChild<QCheckBox*>(QStringLiteral("mineWithGpu"));
            if (cpu && gpu && cpu->isVisible() && gpu->isVisible() && cpu->isChecked() && !gpu->isChecked()) {
                gpu->setChecked(true);
                independent = cpu->isChecked() && gpu->isChecked() && !page.isMining();
            }
            cpuArgs = PoolMiningDialog::firstPartyArguments("payout", false, {});
            gpuArgs = PoolMiningDialog::firstPartyArguments("payout", true, "/pinned/quark-screen.cl");
        }
        SelectParams(CBaseChainParams::MAIN);
        const bool mainnet = PoolMiningDialog::firstPartyPreview();
        const auto blockedArgs = PoolMiningDialog::firstPartyArguments("payout", true, "/pinned/quark-screen.cl");
        mapArgs.erase("-regtestpoolminingport");
        mapArgs.erase("-regtestfirstpartypoolminer");
        QVERIFY(independent);
        QVERIFY(!mainnet);
        QCOMPARE(blockedArgs, (QStringList{"--pool-gpu", "payout", "/pinned/quark-screen.cl"}));
        QCOMPARE(cpuArgs, (QStringList{"--regtest-loopback", "16423", "payout", "1"}));
        QCOMPARE(gpuArgs, (QStringList{"--regtest-opencl", "16423", "payout", "/pinned/quark-screen.cl"}));
    }
};

int runPoolMiningTests()
{
    PoolMiningTests tests;
    return QTest::qExec(&tests);
}

#include "poolminingtests.moc"
