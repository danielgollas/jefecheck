// SPDX-License-Identifier: GPL-2.0-or-later
#include "RemotePanel_qt.h"
#include "qticons.h"
#include "CollapsibleSection_qt.h"
#include "SequenceLoadBridge_qt.h"
#include "RemoteSessionGroups_qt.h"
#include "UiMetrics_qt.h"

#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QProgressBar>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QRadioButton>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QComboBox>
#include <QCheckBox>
#include <QInputDialog>
#include <QListWidgetItem>
#include <QSplitter>
#include <QSysInfo>
#include <QTabWidget>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

#include <thread>
#include <unordered_map>

namespace {

// Session-health colors, matching the statusDot_ palette (green
// connected/good, amber warn/relay, gray unknown/no-stats).
const char* kHealthGood = "#5bb07a";
const char* kHealthWarn = "#d6a15b";
const char* kHealthGray = "#6a6a70";

// Scoped stylesheet. The theme (jefecheck_dark.qss) sizes and colours every
// control at the shared 24 px density; this adds only what the Remote dock
// needs on top: muted section labels, the primary (accent) and danger buttons,
// the joined Host/Cloud/Join segments, form cards and chat bubbles. No font
// sizes or paddings here, so nothing drifts off 13 px text and 24 px rows.
const char* kRemoteStyle = R"(
#panel_remote QLabel[role="section"] { color: #a0a0a0; font-weight: 600; }
/* Primary action (Start hosting, Host on JefeCheck Cloud, Join, Admit, Send):
   the theme button with the accent hint at rest. Checked stays the theme's. */
#panel_remote QPushButton[accent="true"] { border-color: #8a5a2a; color: #e8b884; font-weight: 600; }
#panel_remote QPushButton[accent="true"]:hover { border-color: #d4771e; }
#panel_remote QPushButton[accent="true"]:disabled { border-color: #2c2c2c; color: #666666; }
#panel_remote QPushButton[danger="true"] { border-color: #5a3a3a; color: #e0836c; }
#panel_remote QPushButton[danger="true"]:hover { background-color: #3a2a2a; border-color: #8a4a44; color: #f0a090; }
#panel_remote QPushButton[segment="true"] { border-radius: 0; font-weight: 600; }
#panel_remote QPushButton[segment="true"][segpos="left"] {
    border-top-left-radius: 4px; border-bottom-left-radius: 4px;
}
#panel_remote QPushButton[segment="true"][segpos="mid"] { border-left: none; }
#panel_remote QPushButton[segment="true"][segpos="right"] {
    border-top-right-radius: 4px; border-bottom-right-radius: 4px; border-left: none;
}
#panel_remote QWidget[card="true"] { background: #2a2a2a; border: 1px solid #3a3a3a; border-radius: 4px; }
#panel_remote QListWidget { background: #1c1c1c; border: 1px solid #3a3a3a; border-radius: 4px; }
#panel_remote QScrollArea[chatsurface="true"], #panel_remote QWidget[chatsurface="true"] {
    background: #1c1c1c; border: 1px solid #3a3a3a; border-radius: 4px;
}
QFrame#chat_bubble { background: #2a2a2a; border: 1px solid #3a3a3a; border-radius: 4px; }
QFrame#chat_bubble[self="true"] { background: #2e2620; border-color: #7a4a1e; }
QLabel#chat_header { color: #a0a0a0; background: transparent; border: none; }
QLabel#chat_message { color: #dcdcdc; background: transparent; border: none; }
QLabel#chat_system { color: #a0a0a0; font-style: italic; background: transparent; border: none; }
)";

// Every form in the dock: no margins of its own, the grid's 8 px spacing, and
// fields that fill the column (macOS forms otherwise keep them at sizeHint).
void tuneForm(QFormLayout* form) {
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(jefe::qt::ui::kGap);
    form->setVerticalSpacing(jefe::qt::ui::kGap);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
}

// A form card's own padding.
void cardMargins(QLayout* l) {
    l->setContentsMargins(jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup,
                          jefe::qt::ui::kGapGroup, jefe::qt::ui::kGapGroup);
}

// The status dot and the participant health dots: one painted 9 px disc.
void setDotColor(QLabel* dot, const QString& color) {
    dot->setStyleSheet(QString("border-radius: 4px; background: %1;").arg(color));
}

// Build a Host form into `page` and expose its fields. Returns the page widget.
QWidget* makeHostPage(QLineEdit*& nameOut, QSpinBox*& portOut,
                      QLineEdit*& passwordOut, QPushButton*& startBtnOut) {
    auto* page = new QWidget();
    nameOut = new QLineEdit(page);
    nameOut->setObjectName("remote.server.name.edit");
    nameOut->setPlaceholderText("Session name");
    portOut = new QSpinBox(page);
    portOut->setObjectName("remote.server.port.spin");
    portOut->setRange(1024, 65535);
    portOut->setValue(60000);
    passwordOut = new QLineEdit(page);
    passwordOut->setObjectName("remote.server.password.edit");
    passwordOut->setEchoMode(QLineEdit::Password);
    passwordOut->setPlaceholderText("Optional");
    startBtnOut = new QPushButton("Start hosting", page);
    startBtnOut->setObjectName("remote.server.start.button");
    startBtnOut->setProperty("accent", true);
    startBtnOut->setToolTip("Host a session on this computer; others join with its IP address and port");

    auto* form = new QFormLayout(page);
    tuneForm(form);
    cardMargins(form);
    form->addRow("Name", nameOut);
    form->addRow("Port", portOut);
    form->addRow("Password", passwordOut);
    form->addRow(QString(), startBtnOut);
    return page;
}

// Google Desktop-app OAuth client. Its "secret" is not confidential but Google demands it
// and the repo is public: -DJEFECHECK_GOOGLE_CLIENT_SECRET, env var, or ~/.config/jefecheck/google_client.json.
constexpr const char* kGoogleDesktopClientId =
    "424897654904-s5i61ngt4gm2ir8kihqt4d7qcro5g0db.apps.googleusercontent.com";

#ifdef JEFECHECK_GOOGLE_CLIENT_SECRET
constexpr const char* kBuiltInGoogleClientSecret = JEFECHECK_GOOGLE_CLIENT_SECRET;
#else
constexpr const char* kBuiltInGoogleClientSecret = "";
#endif

/** Path of the credentials file Google's console downloads. */
static QString googleClientFilePath() {
    return QDir::homePath() +
           QStringLiteral("/.config/jefecheck/google_client.json");
}

/** Build-time secret, else the environment, else the downloaded credentials file; "" means sign-in unavailable. */
static std::string googleClientSecret() {
    if (kBuiltInGoogleClientSecret[0] != '\0') return kBuiltInGoogleClientSecret;

    const QByteArray env = qgetenv("JEFECHECK_GOOGLE_CLIENT_SECRET");
    if (!env.isEmpty()) return env.toStdString();

    QFile f(googleClientFilePath());
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if (!doc.isObject()) return {};
    // Google nests under "installed" for a desktop client and "web" for a web
    // one; accept either.
    const QJsonObject root = doc.object();
    const QJsonObject creds = root.contains(QStringLiteral("installed"))
                                  ? root.value(QStringLiteral("installed")).toObject()
                                  : root.value(QStringLiteral("web")).toObject();
    return creds.value(QStringLiteral("client_secret")).toString().toStdString();
}

/** Seconds as HH:MM:SS — the same unit and format the admin console uses. */
QString formatDurationHMS(long long seconds) {
    const bool negative = seconds < 0;
    long long total = negative ? -seconds : seconds;
    const long long h = total / 3600;
    const long long m = (total % 3600) / 60;
    const long long s = total % 60;
    return QStringLiteral("%1%2:%3:%4")
        .arg(negative ? "-" : "")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

QLabel* sectionLabel(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setProperty("role", "section");
    return l;
}

// Default coordinator URL: env JEFECHECK_COORDINATOR_URL wins, else the
// QSettings "Remote/coordinatorUrl" the last successful connect saved, else "".
QString defaultCoordinatorUrl() {
    const QString env = QProcessEnvironment::systemEnvironment().value(
        "JEFECHECK_COORDINATOR_URL");
    if (!env.isEmpty()) return env;
    return QSettings().value("Remote/coordinatorUrl").toString();
}

// Build the JefeCheck Cloud page, mirroring makeHostPage. No password row (the
// protocol has none) and no URL row (Preferences -> Remote); the result block stays hidden.
QWidget* makeCloudPage(QComboBox*& groupOut, QPushButton*& newGroupOut,
                       QLineEdit*& hostNameOut, QCheckBox*& knockOut,
                       QLineEdit*& passwordOut, QSpinBox*& timeoutOut,
                       QSpinBox*& maxPeersOut, QPushButton*& hostBtnOut,
                       QWidget*& resultBoxOut, QLineEdit*& codeOut,
                       QPushButton*& copyBtnOut, QLabel*& accountOut,
                       QPushButton*& signOutOut) {
    auto* page = new QWidget();
    auto* v = new QVBoxLayout(page);
    cardMargins(v);
    v->setSpacing(jefe::qt::ui::kGap);

    // --- Parent group -----------------------------------------------------
    groupOut = new QComboBox(page);
    groupOut->setObjectName("remote.cloud.group");
    groupOut->setToolTip(
        "Sessions are hosted under a group. Each group remembers its own "
        "admission, password, timeout and capacity settings.");
    newGroupOut = new QPushButton("New…", page);
    newGroupOut->setObjectName("remote.cloud.newGroupBtn");
    newGroupOut->setToolTip("Create a session group");
    jefe::qt::ui::useWidgetRect(newGroupOut);
    auto* groupRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(groupRow, jefe::qt::ui::kGapTight);
    groupRow->addWidget(groupOut, /*stretch*/ 1);
    groupRow->addWidget(newGroupOut);

    hostNameOut = new QLineEdit(page);
    hostNameOut->setObjectName("remote.cloud.hostName");
    hostNameOut->setPlaceholderText("Session name");

    auto* form = new QFormLayout();
    tuneForm(form);
    form->addRow("Group", groupRow);
    form->addRow("Name", hostNameOut);
    v->addLayout(form);

    // --- Host-side settings, saved on the selected group ------------------
    // These belong to the GROUP, not the machine; joiners never see them.
    v->addWidget(sectionLabel("Session settings", page));

    knockOut = new QCheckBox("Ask me before letting each person in", page);
    knockOut->setObjectName("remote.cloud.knock");
    knockOut->setToolTip(
        "Joiners wait in a lobby until you admit them. With this off, anyone "
        "holding the session code joins immediately.");

    passwordOut = new QLineEdit(page);
    passwordOut->setObjectName("remote.cloud.password");
    passwordOut->setEchoMode(QLineEdit::Password);
    passwordOut->setPlaceholderText("Optional");
    passwordOut->setToolTip(
        "Checked in addition to the session code, before anyone reaches your "
        "lobby.");

    timeoutOut = new QSpinBox(page);
    timeoutOut->setObjectName("remote.cloud.idleTimeout");
    timeoutOut->setRange(0, 480);
    timeoutOut->setSuffix(" min");
    timeoutOut->setSpecialValueText("Never");
    timeoutOut->setToolTip(
        "Closes the session, and stops charging credits, after this much "
        "inactivity. Without it a sleeping laptop can hold a session open and "
        "keep the meter running.");

    maxPeersOut = new QSpinBox(page);
    maxPeersOut->setObjectName("remote.cloud.maxParticipants");
    maxPeersOut->setRange(0, 64);
    maxPeersOut->setSpecialValueText("Unlimited");
    maxPeersOut->setToolTip("The most people in the session at once, you included");

    auto* setForm = new QFormLayout();
    tuneForm(setForm);
    setForm->addRow(QString(), knockOut);
    setForm->addRow("Password", passwordOut);
    setForm->addRow("Idle timeout", timeoutOut);
    setForm->addRow("Max people", maxPeersOut);
    v->addLayout(setForm);

    hostBtnOut = new QPushButton("Host on JefeCheck Cloud", page);
    hostBtnOut->setObjectName("remote.cloud.hostBtn");
    hostBtnOut->setProperty("accent", true);
    hostBtnOut->setToolTip("Start the session on JefeCheck Cloud; it gives you a code to share");
    v->addWidget(hostBtnOut);

    // --- Result block: hidden until hosting -------------------------------
    resultBoxOut = new QWidget(page);
    resultBoxOut->setObjectName("remote.cloud.resultBox");
    auto* rv = new QVBoxLayout(resultBoxOut);
    rv->setContentsMargins(0, jefe::qt::ui::kGapTight, 0, 0);
    rv->setSpacing(jefe::qt::ui::kGap);

    auto* divider = new QFrame(resultBoxOut);
    divider->setFrameShape(QFrame::HLine);
    divider->setStyleSheet("color: #3a3a3a;");
    rv->addWidget(divider);

    codeOut = new QLineEdit(resultBoxOut);
    codeOut->setObjectName("remote.cloud.sessionCode");
    codeOut->setReadOnly(true);
    codeOut->setPlaceholderText("Session code appears here");
    copyBtnOut = jefe::qticons::makeIconButton(resultBoxOut, jefe::qticons::copy(),
        "Copy the session code to the clipboard", "Copy");
    copyBtnOut->setObjectName("remote.cloud.copyBtn");
    auto* codeRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(codeRow, jefe::qt::ui::kGapTight);
    codeRow->addWidget(codeOut, /*stretch*/ 1);
    codeRow->addWidget(copyBtnOut);

    accountOut = new QLabel("Not signed in", resultBoxOut);
    accountOut->setObjectName("remote.cloud.account");
    accountOut->setTextFormat(Qt::PlainText);
    signOutOut = new QPushButton("Sign out", resultBoxOut);
    signOutOut->setObjectName("remote.cloud.signOutBtn");
    jefe::qt::ui::useWidgetRect(signOutOut);
    auto* acctRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(acctRow, jefe::qt::ui::kGapTight);
    acctRow->addWidget(accountOut, /*stretch*/ 1);
    acctRow->addWidget(signOutOut);

    // NOTE: credits are deliberately NOT here; they live in the status header
    // and appear only while hosting.
    auto* rform = new QFormLayout();
    tuneForm(rform);
    rform->addRow("Session code", codeRow);
    rform->addRow("Account", acctRow);
    rv->addLayout(rform);

    resultBoxOut->setVisible(false);
    v->addWidget(resultBoxOut);
    return page;
}

// Unified Join page: session code OR IP address. Joining a cloud session
// needs no account, so there is no sign-in affordance.
QWidget* makeJoinPage(QLineEdit*& nameOut, QRadioButton*& modeCodeOut,
                      QRadioButton*& modeIpOut, QLineEdit*& codeOut,
                      QWidget*& ipRowsOut, QLineEdit*& ipOut,
                      QSpinBox*& portOut, QLineEdit*& passwordOut,
                      QPushButton*& connectBtnOut) {
    auto* page = new QWidget();
    auto* v = new QVBoxLayout(page);
    cardMargins(v);
    v->setSpacing(jefe::qt::ui::kGap);

    nameOut = new QLineEdit(page);
    nameOut->setObjectName("remote.client.name.edit");
    nameOut->setPlaceholderText("Your nickname");
    auto* nameForm = new QFormLayout();
    tuneForm(nameForm);
    nameForm->addRow("Nickname", nameOut);
    v->addLayout(nameForm);

    modeCodeOut = new QRadioButton("Session code", page);
    modeCodeOut->setObjectName("remote.join.modeCode");
    modeIpOut = new QRadioButton("IP address", page);
    modeIpOut->setObjectName("remote.join.modeIp");
    modeCodeOut->setChecked(true);
    auto* modeRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(modeRow, jefe::qt::ui::kGapGroup);
    modeRow->addWidget(modeCodeOut);
    modeRow->addWidget(modeIpOut);
    modeRow->addStretch(1);
    auto* modeForm = new QFormLayout();
    tuneForm(modeForm);
    modeForm->addRow("Join with", modeRow);
    v->addLayout(modeForm);

    codeOut = new QLineEdit(page);
    codeOut->setObjectName("remote.join.code");
    codeOut->setPlaceholderText("JEFE-XXXX");
    auto* codeForm = new QFormLayout();
    tuneForm(codeForm);
    codeForm->addRow("Code", codeOut);
    auto* codeWrap = new QWidget(page);
    codeWrap->setLayout(codeForm);
    v->addWidget(codeWrap);

    // IP mode keeps today's fields verbatim.
    ipOut = new QLineEdit(page);
    ipOut->setObjectName("remote.client.ip.edit");
    ipOut->setPlaceholderText("Server IP / hostname");
    portOut = new QSpinBox(page);
    portOut->setObjectName("remote.client.port.spin");
    portOut->setRange(1024, 65535);
    portOut->setValue(60000);
    passwordOut = new QLineEdit(page);
    passwordOut->setObjectName("remote.client.password.edit");
    passwordOut->setEchoMode(QLineEdit::Password);
    passwordOut->setPlaceholderText("Optional");
    auto* ipForm = new QFormLayout();
    tuneForm(ipForm);
    ipForm->addRow("Server", ipOut);
    ipForm->addRow("Port", portOut);
    ipForm->addRow("Password", passwordOut);
    ipRowsOut = new QWidget(page);
    ipRowsOut->setLayout(ipForm);
    ipRowsOut->setVisible(false);
    v->addWidget(ipRowsOut);

    connectBtnOut = new QPushButton("Join", page);
    connectBtnOut->setObjectName("remote.client.connect.button");
    connectBtnOut->setProperty("accent", true);
    connectBtnOut->setToolTip("Join the session with this code, or at this address");
    v->addWidget(connectBtnOut);

    // Exactly one set of fields is visible, so the panel sizes to the mode in
    // use rather than reserving space for both.
    QObject::connect(modeCodeOut, &QRadioButton::toggled, page,
                     [codeWrap, ipRowsOut](bool on) {
                         codeWrap->setVisible(on);
                         ipRowsOut->setVisible(!on);
                     });
    return page;
}

}  // namespace

RemoteDialog_Qt::RemoteDialog_Qt(QWidget* parent) : QWidget(parent) {
    setObjectName("panel_remote");
    setStyleSheet(kRemoteStyle);

    // ---- Status header: colored dot + text -------------------------------
    // A painted disc like the participant health dots, not a text glyph.
    statusDot_ = new QLabel(this);
    statusDot_->setObjectName("remote.status.dot");
    statusDot_->setFixedSize(9, 9);
    statusDot_->setProperty(jefe::qt::ui::kDensityExemptProperty, true);   // painted, no text
    setDotColor(statusDot_, kHealthGray);
    statusLabel_ = new QLabel("Not connected", this);
    statusLabel_->setObjectName("remote.status.label");
    statusLabel_->setMinimumHeight(jefe::qt::ui::kControlH);
    statusLabel_->setWordWrap(true);   // long states wrap in a 300 px dock
    auto* statusRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(statusRow);
    statusRow->addWidget(statusDot_);
    statusRow->addWidget(statusLabel_, /*stretch*/ 1);

    // Credits: visible only WHILE HOSTING (a joiner has no balance; joining is
    // free). refreshCreditsVisibility() owns the hiding; this only builds it.
    creditsLabel_ = new QLabel(QString(), this);
    creditsLabel_->setObjectName("remote.status.credits");
    creditsLabel_->setTextFormat(Qt::PlainText);
    creditsLabel_->setToolTip("Credits remaining on this account.");
    creditsLabel_->setVisible(false);
    statusRow->addWidget(creditsLabel_);

    // ---- Connect section (shown when disconnected): Host / Join ----------
    // A segmented toggle shows one form so the panel sizes to it (not the tallest page).
    hostToggle_ = new QPushButton("Host", this);
    cloudToggle_ = new QPushButton("Cloud", this);
    joinToggle_ = new QPushButton("Join", this);
    for (auto* b : {hostToggle_, cloudToggle_, joinToggle_}) {
        b->setCheckable(true);
        b->setProperty("segment", true);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    hostToggle_->setObjectName("remote.toggle.host");
    cloudToggle_->setObjectName("remote.toggle.cloud");
    joinToggle_->setObjectName("remote.toggle.join");
    hostToggle_->setToolTip("Host a session on this computer; others join with its IP address");
    cloudToggle_->setToolTip("Host through JefeCheck Cloud; others join with a session code");
    joinToggle_->setToolTip("Join a session with a code or an IP address");
    hostToggle_->setProperty("segpos", "left");
    cloudToggle_->setProperty("segpos", "mid");
    joinToggle_->setProperty("segpos", "right");
    hostToggle_->setChecked(true);
    auto* segRow = new QHBoxLayout();
    segRow->setContentsMargins(0, 0, 0, 0);
    segRow->setSpacing(0);
    segRow->addWidget(hostToggle_);
    segRow->addWidget(cloudToggle_);
    segRow->addWidget(joinToggle_);

    hostForm_ = makeHostPage(serverNameEdit_, serverPortSpin_,
                             serverPasswordEdit_, startServerBtn_);
    cloudForm_ = makeCloudPage(cloudGroupCombo_, cloudNewGroupBtn_,
                               cloudHostNameEdit_, cloudKnockCheck_,
                               cloudPasswordEdit_, cloudTimeoutSpin_,
                               cloudMaxPeersSpin_, cloudHostBtn_,
                               cloudResultBox_, cloudSessionCodeEdit_,
                               cloudCopyBtn_, cloudAccountLabel_,
                               cloudSignOutBtn_);
    joinForm_ = makeJoinPage(clientNameEdit_, joinModeCodeRadio_,
                             joinModeIpRadio_, joinCodeEdit_, joinIpRows_,
                             clientIPEdit_, clientPortSpin_,
                             clientPasswordEdit_, connectClientBtn_);
    clientNameEdit_->setText(QSysInfo::machineHostName());
    for (auto* f : {hostForm_, cloudForm_, joinForm_}) {
        f->setProperty("card", true);
        f->setAttribute(Qt::WA_StyledBackground, true);  // paint QSS bg on plain QWidget
    }
    cloudForm_->setVisible(false);
    joinForm_->setVisible(false);

    connectPanel_ = new QWidget(this);
    connectPanel_->setObjectName("remote.connect.panel");
    auto* connectLayout = new QVBoxLayout(connectPanel_);
    connectLayout->setContentsMargins(0, 0, 0, 0);
    connectLayout->setSpacing(jefe::qt::ui::kGap);
    connectLayout->addLayout(segRow);
    connectLayout->addWidget(hostForm_);
    connectLayout->addWidget(cloudForm_);
    connectLayout->addWidget(joinForm_);

    // 0 = Host, 1 = Cloud, 2 = Join.
    auto selectMode = [this](int mode) {
        hostToggle_->setChecked(mode == 0);
        cloudToggle_->setChecked(mode == 1);
        joinToggle_->setChecked(mode == 2);
        hostForm_->setVisible(mode == 0);
        cloudForm_->setVisible(mode == 1);
        joinForm_->setVisible(mode == 2);
    };
    connect(hostToggle_,  &QPushButton::clicked, this, [selectMode]() { selectMode(0); });
    connect(cloudToggle_, &QPushButton::clicked, this, [selectMode]() { selectMode(1); });
    connect(joinToggle_,  &QPushButton::clicked, this, [selectMode]() { selectMode(2); });

    // ---- Session section (shown when connected) --------------------------
    participantsHeader_ = sectionLabel("Participants", this);
    participantsHeader_->setWordWrap(true);   // "Participants (n) · m waiting" wraps beside End Session
    participantsList_ = new QListWidget(this);
    participantsList_->setObjectName("remote.participants");
    participantsList_->setMaximumHeight(96);

    auto* chatHeader = sectionLabel("Chat", this);
    chatHeader->setObjectName("remote.chat.header");
    chatScroll_ = new QScrollArea(this);
    chatScroll_->setObjectName("remote.chatscroll");
    chatScroll_->setProperty("chatsurface", true);   // styled via [chatsurface]
    chatScroll_->setWidgetResizable(true);
    chatScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    chatScroll_->setFrameShape(QFrame::NoFrame);
    chatContent_ = new QWidget(chatScroll_);
    chatContent_->setObjectName("remote.chatcontent");
    chatContent_->setProperty("chatsurface", true);
    chatContent_->setAttribute(Qt::WA_StyledBackground, true);  // paint QSS bg
    chatLayout_ = new QVBoxLayout(chatContent_);
    chatLayout_->setContentsMargins(jefe::qt::ui::kGap, jefe::qt::ui::kGap,
                                    jefe::qt::ui::kGap, jefe::qt::ui::kGap);
    chatLayout_->setSpacing(jefe::qt::ui::kGap);
    // Empty state: says how to send the first message; hidden once there is one.
    chatEmpty_ = new QLabel("No messages yet. Type below, or press Return in the viewer.", chatContent_);
    chatEmpty_->setObjectName("chat_system");
    chatEmpty_->setAlignment(Qt::AlignHCenter);
    chatEmpty_->setWordWrap(true);
    chatLayout_->addWidget(chatEmpty_);
    chatLayout_->addStretch(1);   // keeps bubbles packed to the top
    chatScroll_->setWidget(chatContent_);
    chatLogBox_ = nullptr;   // chat log is now always visible in the session view

    chatInput_ = new QLineEdit(this);
    chatInput_->setObjectName("remote.chatinput");
    chatInput_->setPlaceholderText("Message…");
    chatInput_->setClearButtonEnabled(true);
    // Dedicated Send button next to the input — the native chat pattern, and it
    // makes the send affordance obvious (Enter also sends).
    auto* sendBtn = jefe::qticons::makeIconButton(this, jefe::qticons::send(),
        "Send the message (Enter)", "Send");
    sendBtn->setObjectName("remote.chat.send");
    sendBtn->setProperty("accent", true);
    auto* chatInputRow = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(chatInputRow, jefe::qt::ui::kGapTight);
    chatInputRow->addWidget(chatInput_, /*stretch*/ 1);
    chatInputRow->addWidget(sendBtn);

    // End/Leave lives in the session header, away from the chat input; text is
    // set in refreshConnectionState (host "End Session" vs client "Leave").
    disconnectBtn_ = new QPushButton("Leave", this);
    disconnectBtn_->setObjectName("remote.disconnect.button");
    disconnectBtn_->setProperty("danger", true);
    jefe::qt::ui::useWidgetRect(disconnectBtn_);
    auto* sessionHeader = new QHBoxLayout();
    jefe::qt::ui::applyRowMetrics(sessionHeader);
    sessionHeader->addWidget(participantsHeader_, /*stretch*/ 1);
    sessionHeader->addWidget(disconnectBtn_);

    errorLabel_ = new QLabel(QString(), this);
    errorLabel_->setObjectName("remote.error");
    errorLabel_->setStyleSheet("color: #e0836c;");   // 5.9:1 on the panel
    errorLabel_->setWordWrap(true);

    // Cloud-host code banner: keeps the assigned session code visible (with a
    // Copy button) while connected as a cloud host (remoteSessionCode() non-empty).
    cloudCodeBanner_ = new QWidget(this);
    cloudCodeBanner_->setObjectName("remote.cloud.codeBanner");
    cloudCodeBanner_->setProperty("card", true);
    cloudCodeBanner_->setAttribute(Qt::WA_StyledBackground, true);
    cloudCodeBannerLabel_ = new QLabel(QString(), cloudCodeBanner_);
    cloudCodeBannerLabel_->setObjectName("remote.cloud.codeBanner.label");
    cloudCodeBannerLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* bannerCopyBtn = jefe::qticons::makeIconButton(cloudCodeBanner_, jefe::qticons::copy(),
        "Copy the session code to the clipboard", "Copy");
    bannerCopyBtn->setObjectName("remote.cloud.codeBanner.copyBtn");
    auto* bannerLay = new QHBoxLayout(cloudCodeBanner_);
    bannerLay->setContentsMargins(jefe::qt::ui::kGap, jefe::qt::ui::kGapTight,
                                  jefe::qt::ui::kGapTight, jefe::qt::ui::kGapTight);
    bannerLay->setSpacing(jefe::qt::ui::kGapTight);
    bannerLay->addWidget(cloudCodeBannerLabel_, /*stretch*/ 1);
    bannerLay->addWidget(bannerCopyBtn);
    cloudCodeBanner_->setVisible(false);
    connect(bannerCopyBtn, &QPushButton::clicked,
            this, &RemoteDialog_Qt::copySessionCodeToClipboard);

    sessionBox_ = new QWidget(this);
    auto* sessionLayout = new QVBoxLayout(sessionBox_);
    sessionLayout->setContentsMargins(0, 0, 0, 0);
    sessionLayout->setSpacing(jefe::qt::ui::kGap);
    sessionLayout->addLayout(sessionHeader);
    sessionLayout->addWidget(cloudCodeBanner_);
    sessionLayout->addWidget(participantsList_);
    sessionLayout->addWidget(chatHeader);
    sessionLayout->addWidget(chatScroll_, /*stretch*/ 1);
    sessionLayout->addLayout(chatInputRow);

    connect(sendBtn, &QPushButton::clicked, this, &RemoteDialog_Qt::onChatSubmit);

    // ---- Connection log (collapsible section, de-emphasized, at bottom) --
    netLogView_ = new QTextEdit(this);
    netLogView_->setObjectName("remote.netlog");
    netLogView_->setReadOnly(true);
    netLogView_->setMinimumHeight(60);
    // No max height — the splitter below lets the user size the log against
    // the chat area.
    netLogView_->setPlaceholderText(
        "Connection activity (nicknames, sync, connect/disconnect) appears here "
        "once you host or join a session.");
    auto* netLogSection = new CollapsibleSection(tr("Connection log"), this);
    netLogSection->setObjectName("remote.netlogsection");
    netLogSection->setContentWidget(netLogView_);
    netLogBox_ = nullptr;   // replaced by the reusable CollapsibleSection

    // Sensible defaults so local testing needs no typing.
    serverNameEdit_->setText("server");
    clientIPEdit_->setText("127.0.0.1");
    clientNameEdit_->setText(QSysInfo::machineHostName());

    // Chat area (sessionBox_) and the connection log share a vertical splitter;
    // the chat gets the stretch, the log stays compact but resizable.
    auto* sessionSplitter = new QSplitter(Qt::Vertical, this);
    sessionSplitter->setObjectName("remote.sessionsplitter");
    sessionSplitter->setChildrenCollapsible(false);
    sessionSplitter->addWidget(sessionBox_);
    sessionSplitter->addWidget(netLogSection);
    sessionSplitter->setStretchFactor(0, 1);   // chat grows
    sessionSplitter->setStretchFactor(1, 0);   // log stays compact
    sessionSplitter->setSizes({400, 120});

    // ---- Knock panel (joiner side) ---------------------------------------
    // Shown INSTEAD of the connect forms; the bar is indeterminate on purpose (not hung).
    knockPanel_ = new QWidget(this);
    knockPanel_->setObjectName("remote.knock.panel");
    // A card, not floating text: waiting is a state the app is IN. The amber
    // matches the status dot for the same phase.
    knockPanel_->setStyleSheet(
        "#remote\\.knock\\.panel {"
        "  background-color: #241f1a;"
        "  border: 1px solid #4a3a28;"
        "  border-radius: 4px;"
        "}");
    {
        auto* kl = new QVBoxLayout(knockPanel_);
        cardMargins(kl);
        kl->setSpacing(jefe::qt::ui::kGap);

        // Weight carries the title; the dock keeps one 13 px text size.
        auto* title = new QLabel(QStringLiteral("Waiting to be let in"), knockPanel_);
        title->setObjectName("remote.knock.title");
        title->setStyleSheet("font-weight: 600;");
        kl->addWidget(title);

        knockDetail_ = new QLabel(knockPanel_);
        knockDetail_->setObjectName("remote.knock.detail");
        knockDetail_->setWordWrap(true);
        knockDetail_->setStyleSheet("color: #a0a0a0;");
        kl->addWidget(knockDetail_);

        knockBar_ = new QProgressBar(knockPanel_);
        knockBar_->setObjectName("remote.knock.bar");
        knockBar_->setRange(0, 0);        // indeterminate — animates by itself
        knockBar_->setTextVisible(false);
        knockBar_->setFixedHeight(4);
        knockBar_->setStyleSheet(
            "QProgressBar { background-color: #322a22; border: none;"
            "               border-radius: 2px; }"
            "QProgressBar::chunk { background-color: #d6a15b;"
            "                      border-radius: 2px; }");
        kl->addWidget(knockBar_);

        auto* krow = new QHBoxLayout();
        krow->addStretch(1);
        knockCancelBtn_ = new QPushButton(QStringLiteral("Cancel"), knockPanel_);
        knockCancelBtn_->setObjectName("remote.knock.cancel");
        knockCancelBtn_->setToolTip("Stop waiting and leave the queue");
        krow->addWidget(knockCancelBtn_);
        kl->addLayout(krow);
    }
    knockPanel_->setVisible(false);
    // Same action as the repurposed Join button: stop waiting, leave the queue.
    connect(knockCancelBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::onJoinCloudClicked);

    // ---- Assemble --------------------------------------------------------
    auto* outer = new QVBoxLayout(this);
    jefe::qt::ui::applyGroupMetrics(outer);
    // A wide (bottom or floating) dock keeps the forms at a readable width,
    // left-aligned, instead of stretching 300 px fields across the window.
    connectPanel_->setMaximumWidth(480);
    knockPanel_->setMaximumWidth(480);
    outer->addLayout(statusRow);
    outer->addWidget(connectPanel_);
    outer->addWidget(knockPanel_);
    outer->addWidget(errorLabel_);
    // Offline, the spacer takes the slack so the collapsed connection log sits
    // at the bottom of the dock instead of floating mid-panel; in a session the
    // splitter (chat + log) takes it. refreshConnectionState swaps the stretch.
    outer->addStretch(1);
    outer->addWidget(sessionSplitter, /*stretch*/ 0);
    outerLayout_ = outer;

    connect(startServerBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::onStartServerClicked);
    // --- Session groups ---------------------------------------------------
    // Populate before connecting so filling the combo doesn't fire currentTextChanged.
    cloudGroupCombo_->addItems(jefe::qt::sessionGroupNames());
    cloudGroupCombo_->setCurrentText(jefe::qt::activeSessionGroup());
    loadGroupIntoForm(cloudGroupCombo_->currentText());

    connect(cloudGroupCombo_, &QComboBox::currentTextChanged,
            this, [this](const QString& name) { loadGroupIntoForm(name); });
    connect(cloudNewGroupBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::onNewGroupClicked);
    // Write through on every edit: this panel has no OK/Apply, so a deferred
    // save would silently lose settings when the dock is closed.
    connect(cloudKnockCheck_, &QCheckBox::toggled,
            this, [this](bool) { saveFormIntoGroup(); });
    connect(cloudPasswordEdit_, &QLineEdit::editingFinished,
            this, [this]() { saveFormIntoGroup(); });
    connect(cloudTimeoutSpin_, &QSpinBox::valueChanged,
            this, [this](int) { saveFormIntoGroup(); });
    connect(cloudMaxPeersSpin_, &QSpinBox::valueChanged,
            this, [this](int) { saveFormIntoGroup(); });
    connect(cloudHostNameEdit_, &QLineEdit::editingFinished,
            this, [this]() { saveFormIntoGroup(); });

    connect(cloudHostBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::onCreateCloudClicked);
    // One Join button serves both modes; onJoinCloudClicked dispatches on the
    // radio so the LAN path stays exactly as it was.
    connect(connectClientBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::onJoinCloudClicked);
    // Sign out is per-coordinator, matching how tokens are stored: signing out
    // of JefeCheck Cloud leaves a self-hosted coordinator's session alone.
    cloudSignOutBtn_->setEnabled(false);
    connect(cloudSignOutBtn_, &QPushButton::clicked, this, [this]() {
        if (authSession_ != nullptr) authSession_->signOut();
        cloudAccountLabel_->setText(QStringLiteral("Not signed in"));
        cloudSignOutBtn_->setEnabled(false);
    });

    connect(cloudCopyBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::copySessionCodeToClipboard);
    connect(disconnectBtn_, &QPushButton::clicked,
            this, &RemoteDialog_Qt::onDisconnectClicked);
    connect(chatInput_, &QLineEdit::returnPressed,
            this, &RemoteDialog_Qt::onChatSubmit);

    // Latch the bridge shutdown flag on app quit so a detached cloud-connect
    // worker still in flight won't touch networkManager as globals tear down.
    connect(qApp, &QCoreApplication::aboutToQuit, this,
            []() { jefe::qt::beginBridgeShutdown(); });

    refreshConnectionState();
}

void RemoteDialog_Qt::onChatSubmit() {
    const QString text = chatInput_->text().trimmed();
    if (text.isEmpty() || !jefe::qt::isRemoteConnected()) return;
    jefe::qt::sendChatMessageText(text.toStdString());
    chatInput_->clear();
    refreshConnectionState();   // reflect the sent line in the chat log
}

void RemoteDialog_Qt::onStartServerClicked() {
    clearUiPreview();   // a real action always wins over --ui-preview
    jefe::qt::RemoteServerParams p;
    p.serverName = serverNameEdit_->text().toStdString();
    p.port       = serverPortSpin_->value();
    p.password   = serverPasswordEdit_->text().toStdString();
    jefe::qt::connectAsServer(p);
    refreshConnectionState();
}

void RemoteDialog_Qt::onConnectClientClicked() {
    clearUiPreview();   // a real action always wins over --ui-preview
    jefe::qt::RemoteClientParams p;
    p.clientName = clientNameEdit_->text().toStdString();
    p.serverIP   = clientIPEdit_->text().toStdString();
    p.port       = clientPortSpin_->value();
    p.password   = clientPasswordEdit_->text().toStdString();
    jefe::qt::connectAsClient(p);
    refreshConnectionState();
}

void RemoteDialog_Qt::onDisconnectClicked() {
    clearUiPreview();   // a real action always wins over --ui-preview
    jefe::qt::disconnectRemote();
    // Clear the last cloud code so a fresh Create shows a fresh code.
    cloudSessionCodeEdit_->clear();
    cloudCopyBtn_->setEnabled(false);
    refreshConnectionState();
}

// --- Cloud (coordinator) mode --------------------------------------

// Runs the coordinator connect `work` (up to ~5s) on a detached worker thread,
// then calls onCloudConnectFinished(wasHost) on the GUI thread (QPointer-guarded).
void RemoteDialog_Qt::launchCloudConnect(bool wasHost, std::function<void()> work) {
    QPointer<RemoteDialog_Qt> guard(this);
    std::thread([guard, wasHost, work = std::move(work)]() {
        work();   // blocks off the GUI thread
        // Marshal back onto the GUI thread: qApp (main thread) is the context
        // object, and the QPointer says whether the dialog is still alive.
        QMetaObject::invokeMethod(qApp, [guard, wasHost]() {
            if (guard) guard->onCloudConnectFinished(wasHost);
        }, Qt::QueuedConnection);
    }).detach();
}

// Coordinator URL now lives in Preferences -> Remote; the Cloud tab is about
// hosting, not configuration. Env still wins, matching makeTransport.
QString RemoteDialog_Qt::coordinatorUrlSetting() const {
    const QString env = QProcessEnvironment::systemEnvironment().value(
        "JEFECHECK_COORDINATOR_URL");
    if (!env.isEmpty()) return env;
    return QSettings().value("Remote/coordinatorUrl").toString();
}

jefe::auth::AuthSession* RemoteDialog_Qt::authSession() {
    if (authSession_ != nullptr) return authSession_;

    if (!tokenStore_) tokenStore_ = jefe::auth::makeTokenStore();

    jefe::auth::AuthConfig cfg;
    const QString ws = coordinatorUrlSetting().trimmed();
    // Where the HTTP API lives: not derived from the WebSocket URL (on AWS they are
    // separate resources and the WebSocket endpoint answers POSTs with 426).
    {
        const QByteArray env = qgetenv("JEFECHECK_HTTP_API_BASE");
        const QString setting =
            QSettings().value("Remote/httpApiBase").toString().trimmed();
        if (!env.isEmpty()) {
            cfg.httpBase = env.toStdString();
        } else if (!setting.isEmpty()) {
            cfg.httpBase = setting.toStdString();
        } else if (ws.contains(QStringLiteral("execute-api"))) {
            // A raw API Gateway WebSocket URL with no companion: leave httpBase empty so
            // AuthSession fails fast instead of posting credentials at the wrong endpoint.
            cfg.httpBase.clear();
        } else {
            // Self-hosted: one process serves both, so same host, no stage.
            QString http = ws;
            http.replace(QStringLiteral("wss://"), QStringLiteral("https://"));
            http.replace(QStringLiteral("ws://"), QStringLiteral("http://"));
            cfg.httpBase = http.toStdString();
        }
    }
    cfg.account = ws.toStdString();
    cfg.googleClientId = kGoogleDesktopClientId;
    cfg.googleClientSecret = googleClientSecret();

    authSession_ = new jefe::auth::AuthSession(cfg, tokenStore_.get(), this);

    connect(authSession_, &jefe::auth::AuthSession::signedIn, this, [this]() {
        refreshAccountRow();
        if (hostRetryPending_) {
            hostRetryPending_ = false;
            hostWithToken();       // the retry the sign-in was for
        }
    });
    connect(authSession_, &jefe::auth::AuthSession::signInFailed, this,
            [this](QString reason) {
                // ONE attempt. A second automatic try would open another
                // browser window at someone who just declined one.
                hostRetryPending_ = false;
                cloudHostBtn_->setEnabled(true);
                cloudHostBtn_->setText("Host on JefeCheck Cloud");
                errorLabel_->setText("Sign-in failed: " + reason);
                statusLabel_->setText("Not connected");
                shownStatusText_.clear();
            });
    connect(authSession_, &jefe::auth::AuthSession::signedOut, this,
            [this]() { refreshAccountRow(); });

    return authSession_;
}

void RemoteDialog_Qt::refreshAccountRow() {
    if (authSession_ == nullptr) return;
    const QString email = authSession_->email();
    cloudAccountLabel_->setText(email.isEmpty() ? QStringLiteral("Not signed in") : email);
    cloudSignOutBtn_->setEnabled(!email.isEmpty());

    const long long secs = authSession_->creditBalanceSeconds();
    if (secs >= 0 && creditsLabel_ != nullptr) {
        creditsLabel_->setText(formatDurationHMS(secs) + " credits");
    }
}

void RemoteDialog_Qt::onCreateCloudClicked() {
    clearUiPreview();   // a real action always wins over --ui-preview
    const QString url = coordinatorUrlSetting().trimmed();
    if (url.isEmpty()) {
        errorLabel_->setText(
            "No coordinator set. Add its URL in Preferences → Remote → Coordinator.");
        return;
    }

    auto* auth = authSession();

    // Already holding a live access token: host straight away.
    if (!auth->accessToken().empty()) {
        hostWithToken();
        return;
    }

    if (auth->haveStoredToken()) {
        // Silent path: the usual case on every launch after the first. No
        // browser unless the stored token has been rotated away or revoked.
        errorLabel_->clear();
        cloudHostBtn_->setEnabled(false);
        hostRetryPending_ = true;
        cloudHostBtn_->setText("Signing in…");
        statusLabel_->setText("Signing in…");
        shownStatusText_.clear();
        auth->refresh();
        return;
    }

    // No token: host anonymously and see what the coordinator says; the hosted one
    // answers "auth-required" and onCloudConnectFinished signs in and retries.
    hostWithToken();
}

void RemoteDialog_Qt::hostWithToken() {
    const QString url = coordinatorUrlSetting().trimmed();

    cloudHostBtn_->setEnabled(false);
    cloudHostBtn_->setText("Creating session…");
    errorLabel_->clear();
    shownStatusText_.clear();   // force the status label to repaint
    statusLabel_->setText("Creating session…");

    // Persist any in-flight edit before hosting, so the session runs under
    // exactly what the form shows.
    saveFormIntoGroup();

    jefe::qt::RemoteCloudHostParams p;
    p.coordinatorUrl = url.toStdString();
    p.hostName       = cloudHostNameEdit_->text().trimmed().toStdString();
    // Host-side policy from the selected group (the "parent"). Joiners cannot
    // set or override any of this.
    p.requireKnock       = cloudKnockCheck_->isChecked();
    p.sessionPassword    = cloudPasswordEdit_->text().toStdString();
    p.idleTimeoutMinutes = cloudTimeoutSpin_->value();
    p.maxParticipants    = cloudMaxPeersSpin_->value();
    // The access token from the signed-in session; falls back to the env var
    // when empty (keeps the two-window test script working).
    if (authSession_ != nullptr) {
        p.authToken = authSession_->accessToken();
    }
    // The JEFECHECK_COORDINATOR_TOKEN env fallback in makeTransport fills the
    // token, so a hand-supplied token works end to end.
    launchCloudConnect(/*wasHost*/ true, [p]() { jefe::qt::connectAsCloudHost(p); });
}

void RemoteDialog_Qt::onJoinCloudClicked() {
    clearUiPreview();   // a real action always wins over --ui-preview

    // While knocking this button reads "Cancel" (see refreshConnectionState) and
    // means "stop waiting", not "join again".
    if (currentUiState().phase == jefe::qt::RemotePhase::Knocking) {
        jefe::qt::disconnectRemote();
        refreshConnectionState();
        return;
    }

    // The unified Join tab: session code (cloud) or IP address (LAN).
    if (joinModeIpRadio_ != nullptr && joinModeIpRadio_->isChecked()) {
        onConnectClientClicked();
        return;
    }

    const QString url  = coordinatorUrlSetting().trimmed();
    const QString code = joinCodeEdit_->text().trimmed();
    if (url.isEmpty()) {
        errorLabel_->setText(
            "No coordinator set. Add its URL in Preferences → Remote → Coordinator.");
        return;
    }
    if (code.isEmpty()) {
        errorLabel_->setText("Enter a session code to join.");
        return;
    }

    connectClientBtn_->setEnabled(false);
    connectClientBtn_->setText("Joining…");
    errorLabel_->clear();
    shownStatusText_.clear();
    // NOT "waiting for the host": nobody has been asked yet. The real Knocking
    // state comes from the coordinator, via remoteUiState().
    statusLabel_->setText("Joining…");

    jefe::qt::RemoteCloudJoinParams p;
    p.clientName     = clientNameEdit_->text().toStdString();
    p.coordinatorUrl = url.toStdString();
    p.sessionCode    = code.toStdString();
    launchCloudConnect(/*wasHost*/ false, [p]() { jefe::qt::connectAsCloudClient(p); });
}

void RemoteDialog_Qt::onCloudConnectFinished(bool wasHost) {
    // Restore the buttons regardless of outcome.
    cloudHostBtn_->setEnabled(true);
    cloudHostBtn_->setText("Host on JefeCheck Cloud");
    connectClientBtn_->setEnabled(true);
    connectClientBtn_->setText("Join");

    QString failMsg;
    if (wasHost) {
        const QString code = QString::fromStdString(jefe::qt::remoteSessionCode());
        if (!code.isEmpty()) {
            cloudSessionCodeEdit_->setText(code);
            cloudCopyBtn_->setEnabled(true);
            cloudResultBox_->setVisible(true);
        } else {
            // Name the actual cause; the three causes below need different responses.
            const std::string ec = jefe::qt::remoteCoordinatorErrorCode();
            // No secret configured: say so rather than open a browser for a flow that
            // cannot finish (Google rejects the client without one).
            if (ec == "auth-required" && googleClientSecret().empty()) {
                failMsg =
                    "This coordinator requires an account, but this build has no "
                    "Google client secret configured, so sign-in cannot complete. "
                    "Put Google's credentials file at "
                    "~/.config/jefecheck/google_client.json and restart.";
            } else if (ec == "auth-required" &&
                       (authSession() == nullptr ||
                        authSession()->httpBase().empty())) {
                // Caught BEFORE the browser opens: signing in against an unknown API
                // address wastes the user's consent.
                failMsg =
                    "This coordinator requires an account, but the address of its "
                    "HTTP API is not configured, so sign-in cannot complete. Set "
                    "Remote/httpApiBase (or $JEFECHECK_HTTP_API_BASE) to the "
                    "coordinator's https:// endpoint.";
            } else if (ec == "auth-required" && !hostRetryPending_ &&
                authSession() != nullptr) {
                // The coordinator wants an account after all: sign in now. One attempt;
                // hostRetryPending_ keeps a failure from looping a browser open.
                hostRetryPending_ = true;
                cloudHostBtn_->setEnabled(false);
                cloudHostBtn_->setText("Waiting for browser…");
                statusLabel_->setText("Complete sign-in in your browser…");
                shownStatusText_.clear();
                authSession()->signIn();
                return;
            }
            if (ec == "insufficient-credits") {
                failMsg = "You're out of session credits, so the coordinator "
                          "refused to start this session.";
            } else if (ec == "auth-required") {
                failMsg = "This coordinator requires an account, and sign-in "
                          "did not complete.";
            } else if (!ec.empty()) {
                failMsg = QStringLiteral("The coordinator refused the session (%1): %2")
                              .arg(QString::fromStdString(ec),
                                   QString::fromStdString(
                                       jefe::qt::remoteCoordinatorErrorMessage()));
            } else {
                failMsg = "The coordinator did not assign a session code (timed out). "
                          "Check the coordinator URL in Preferences → Remote and try again.";
            }
        }
    }
    shownStatusText_.clear();   // status text may not have changed string-wise
    // refreshConnectionState() rewrites errorLabel_ from remoteErrors(), so set
    // our own failure message AFTER it (only when the backend surfaced none).
    refreshConnectionState();
    if (!failMsg.isEmpty() && errorLabel_->text().isEmpty())
        errorLabel_->setText(failMsg);
}

void RemoteDialog_Qt::copySessionCodeToClipboard() {
    const QString code = QString::fromStdString(jefe::qt::remoteSessionCode());
    if (!code.isEmpty()) QApplication::clipboard()->setText(code);
}

void RemoteDialog_Qt::refreshConnectionState() {
    // --ui-preview paints a state nothing is in; this runs on a timer, so the
    // guard keeps it from hiding the session view. ONE state, sampled once.
    const jefe::qt::RemoteUiState st = currentUiState();
    using Phase = jefe::qt::RemotePhase;

    const QString statusText = QString::fromStdString(st.statusText);
    // Only touch the status label / dot when the text actually changed —
    // setStyleSheet forces a re-polish, and this runs at up to tick rate.
    if (statusText != shownStatusText_) {
        shownStatusText_ = statusText;
        statusLabel_->setText(statusText);
        QString dotColor = kHealthGray;                       // offline
        if (st.inSession)                    dotColor = kHealthGood;
        else if (st.phase == Phase::Connecting ||
                 st.phase == Phase::Knocking)   dotColor = kHealthWarn;
        setDotColor(statusDot_, dotColor);
    }

    // Contextual sections: forms when there is no session, the session view when
    // there is. Knocking replaces the connect forms so a submitted join is visible.
    const bool knocking = st.phase == Phase::Knocking;
    connectPanel_->setVisible(!st.inSession && !knocking);
    if (knockPanel_ != nullptr) knockPanel_->setVisible(knocking);
    sessionBox_->setVisible(st.inSession);
    // Slack goes to the chat in a session, to the spacer above the log otherwise.
    if (outerLayout_ != nullptr && sessionStretchShown_ != int(st.inSession)) {
        sessionStretchShown_ = int(st.inSession);
        const int split = outerLayout_->count() - 1;
        outerLayout_->setStretch(split - 1, st.inSession ? 0 : 1);
        outerLayout_->setStretch(split, st.inSession ? 1 : 0);
    }

    if (knocking) {
        // Stamp the start once per knock, not once per tick.
        if (knockStartedMs_ == 0) knockStartedMs_ = QDateTime::currentMSecsSinceEpoch();
        const qint64 secs =
            (QDateTime::currentMSecsSinceEpoch() - knockStartedMs_) / 1000;
        // Naming the code matters when someone is in more than one queue or may
        // have typed the wrong one.
        QString code = QString::fromStdString(st.sessionCode).trimmed();
        if (code.isEmpty() && joinCodeEdit_ != nullptr)
            code = joinCodeEdit_->text().trimmed();
        QString detail = QStringLiteral(
            "Your request reached the host. They decide when to let you in.");
        if (!code.isEmpty())
            detail += QStringLiteral("\nSession %1").arg(code.toHtmlEscaped());
        detail += secs < 1
            ? QStringLiteral("\nJust asked")
            : QStringLiteral("\nWaiting %1").arg(
                  secs < 60
                      ? QStringLiteral("%1s").arg(secs)
                      : QStringLiteral("%1m %2s").arg(secs / 60).arg(secs % 60));
        if (knockDetail_ != nullptr && knockDetail_->text() != detail)
            knockDetail_->setText(detail);
    } else {
        knockStartedMs_ = 0;
    }
    // Host ends the session for everyone; a joiner just leaves it.
    disconnectBtn_->setText(st.isHost ? "End Session" : "Leave");

    // While knocking, the Join button becomes the way OUT, so a live "Join"
    // can't invite a second knock.
    if (knocking) {
        connectClientBtn_->setEnabled(true);
        connectClientBtn_->setText("Cancel");
        cloudHostBtn_->setEnabled(false);   // can't host while queued elsewhere
    } else if (st.phase == Phase::Offline) {
        connectClientBtn_->setText("Join");
        cloudHostBtn_->setEnabled(true);
    }

    const bool cloudHosting = st.phase == Phase::HostingCloud;
    cloudCodeBanner_->setVisible(cloudHosting);
    if (cloudHosting) {
        cloudCodeBannerLabel_->setText(
            QStringLiteral("Session code: <b>%1</b>")
                .arg(QString::fromStdString(st.sessionCode).toHtmlEscaped()));
        cloudSessionCodeEdit_->setText(QString::fromStdString(st.sessionCode));
        cloudResultBox_->setVisible(true);
        cloudCopyBtn_->setEnabled(true);
    }

    // Credits are one field of the state now, not a separately-derived guess.
    refreshCreditsVisibility(st.showCredits);

    // Rebuild the row widgets only when the participant count moved; the health
    // fields are refreshed every tick via updateParticipantHealthRow.
    const auto participants = jefe::qt::remoteParticipants();
    // Lobby, straight off the resolved state: empty for a joiner, a LAN host and
    // offline, so no call site re-derives who may see it.
    const std::vector<jefe::qt::RemotePendingJoiner>& pending = st.pending;

    QString rosterSig;
    for (const auto& name : participants)
        rosterSig += QString::fromStdString(name) + QLatin1Char('\n');
    rosterSig += QLatin1Char('|');
    for (const auto& p : pending)
        rosterSig += QString::fromStdString(p.joinerId) + QLatin1Char('\n');

    if (!rosterEverBuilt_ || rosterSig != shownRosterSig_) {
        rosterEverBuilt_ = true;
        shownRosterSig_ = rosterSig;
        pendingRowCount_ = (int)pending.size();
        participantsList_->clear();
        // Knocks first: they are the only rows asking the host for something.
        for (const auto& p : pending) {
            auto* item = new QListWidgetItem(participantsList_);
            auto* row = buildPendingJoinerRow(p);
            item->setSizeHint(row->sizeHint());
            participantsList_->setItemWidget(item, row);
        }
        for (const auto& name : participants) {
            const QString qname = QString::fromStdString(name);
            auto* item = new QListWidgetItem(participantsList_);
            auto* row = buildParticipantHealthRow(qname);
            item->setSizeHint(row->sizeHint());
            participantsList_->setItemWidget(item, row);
        }
        // The count names PARTICIPANTS; the knocks are called out separately so
        // "Participants (3)" never quietly includes someone not yet admitted.
        participantsHeader_->setText(
            pending.empty()
                ? QString("Participants (%1)").arg((int)participants.size())
                : QString("Participants (%1) · %2 waiting")
                      .arg((int)participants.size())
                      .arg((int)pending.size()));
    }

    // Announce a new knock on the viewport when the panel is not on screen,
    // reusing the feedback message (Preferences size/fade).
    if (!pending.empty() && !isVisible()) {
        for (const auto& p : pending) {
            if (std::find(announcedKnocks_.begin(), announcedKnocks_.end(),
                          p.joinerId) != announcedKnocks_.end())
                continue;
            announcedKnocks_.push_back(p.joinerId);
            const std::string who =
                p.displayName.empty() ? std::string("Someone") : p.displayName;
            jefe::qt::showViewportMessage(who + " wants to join · press F5");
        }
    }
    // Forget knocks that are gone, so the same person re-knocking later is
    // announced again (an unanswered knock the host missed is worth repeating).
    if (announcedKnocks_.size() > pending.size()) {
        std::vector<std::string> still;
        for (const auto& id : announcedKnocks_)
            for (const auto& p : pending)
                if (p.joinerId == id) { still.push_back(id); break; }
        announcedKnocks_.swap(still);
    }

    // Per-peer session health: drop stale samples on disconnect so a reconnect
    // starts clean (no kbps spike, no reused peer name with a stale total).
    if (!st.inSession) {
        peerHealthSamples_.clear();
    } else if (!participants.empty()) {
        // Build a name -> stat lookup once, then update each visible row (empty
        // remotePeerStats() during a cloud connect gives hasStats=false).
        const auto stats = jefe::qt::remotePeerStats();
        std::unordered_map<std::string, const jefe::qt::RemotePeerStat*> byName;
        byName.reserve(stats.size());
        for (const auto& s : stats) byName[s.name] = &s;

        const auto now = std::chrono::steady_clock::now();
        // Participant i lives at row pendingRowCount_ + i: the lobby rows are
        // above them and are not peers, so they have no health to update.
        const int shown =
            std::min((int)participants.size(),
                     participantsList_->count() - pendingRowCount_);
        for (int i = 0; i < shown; ++i) {
            auto* item = participantsList_->item(pendingRowCount_ + i);
            auto* row = item ? participantsList_->itemWidget(item) : nullptr;
            if (!row) continue;
            const std::string name = participants[static_cast<size_t>(i)];
            auto it = byName.find(name);
            if (it == byName.end()) {
                updateParticipantHealthRow(row, /*hasStats=*/false, false, -1, -1.0, {});
                continue;
            }
            const jefe::qt::RemotePeerStat& s = *it->second;

            // kbps from a byte-delta sample keyed by name; recompute after at least 150ms
            // (div-by-zero, noise at ~60Hz), else keep the last value to avoid flicker.
            auto& sample = peerHealthSamples_[name];
            double kbps = sample.lastKbps;
            if (!sample.hasSample) {
                sample.bytes = s.bytes;
                sample.ts = now;
                sample.hasSample = true;
                kbps = -1.0;   // first sample: no interval to derive a rate from yet
            } else {
                const double dtSec = std::chrono::duration<double>(now - sample.ts).count();
                if (dtSec >= 0.15) {
                    long long deltaBytes =
                        static_cast<long long>(s.bytes) - static_cast<long long>(sample.bytes);
                    if (deltaBytes < 0) deltaBytes = 0;   // counter reset guard (reconnect)
                    kbps = (static_cast<double>(deltaBytes) * 8.0) / 1000.0 / dtSec;
                    sample.bytes = s.bytes;
                    sample.ts = now;
                    sample.lastKbps = kbps;
                }
            }

            updateParticipantHealthRow(row, /*hasStats=*/true, s.connected, s.rttMs, kbps,
                                       QString::fromStdString(s.path));
        }
    }

    const auto errs = jefe::qt::remoteErrors();
    errorLabel_->setText(errs.empty() ? QString()
                                      : QString::fromStdString(errs.back()));

    // Chat: append new bubbles incrementally (preserve scroll unless at bottom);
    // full rebuild if the log shrank (reconnect reset).
    {
        const auto entries = jefe::qt::remoteChatEntries();
        const int total = (int)entries.size();
        if (total < shownChatLines_) {   // log reset (reconnect): rebuild
            QLayoutItem* it;
            while ((it = chatLayout_->takeAt(0)) != nullptr) {
                if (it->widget() && it->widget() != chatEmpty_) it->widget()->deleteLater();
                delete it;
            }
            chatLayout_->addWidget(chatEmpty_);
            chatLayout_->addStretch(1);
            shownChatLines_ = 0;
        }
        auto* bar = chatScroll_->verticalScrollBar();
        const bool atBottom = bar->value() >= bar->maximum() - 4;
        const int appended = total - shownChatLines_;
        for (int i = shownChatLines_; i < total; ++i)
            appendChatBubble(entries[i]);
        shownChatLines_ = total;
        if (chatEmpty_->isHidden() != (total > 0)) chatEmpty_->setVisible(total == 0);
        // Only when new bubbles arrived AND the user was at the bottom;
        // refreshConnectionState() runs at ~60Hz, so don't post every tick.
        if (appended > 0 && atBottom) {
            // Defer so the layout has sized the new bubbles before we scroll.
            QMetaObject::invokeMethod(this, [bar]{ bar->setValue(bar->maximum()); },
                                      Qt::QueuedConnection);
        }
    }

    // Network log is append-only text — append just the new lines.
    appendNewLogLines(netLogView_, jefe::qt::remoteNetworkLog(), shownNetLogLines_);
}

// Appends only lines beyond `shownCount` to `view`. If the source shrank
// (e.g. a reconnect cleared the log), clears and rebuilds once.
void RemoteDialog_Qt::appendNewLogLines(QTextEdit* view,
                                        const std::vector<std::string>& lines,
                                        int& shownCount) {
    const int total = (int)lines.size();
    if (total < shownCount) {         // source reset — rebuild from scratch
        view->clear();
        shownCount = 0;
    }
    for (int i = shownCount; i < total; ++i)
        view->append(QString::fromStdString(lines[i]));
    shownCount = total;
}

namespace {
// packed = (r<<24)|(g<<16)|(b<<8); 0 = unset -> neutral gray.
QString colorToHex(int packed) {
    if (packed == 0) return QStringLiteral("#9a9a9a");
    int r = (packed >> 24) & 0xff, g = (packed >> 16) & 0xff, b = (packed >> 8) & 0xff;
    return QString::asprintf("#%02x%02x%02x", r, g, b);
}
}  // namespace

void RemoteDialog_Qt::appendChatBubble(const jefe::qt::ChatEntry& e) {
    // System / load messages: centered dim line, no bubble.
    if (e.type != 0 /* GFCNETMESSAGETYPE_NORMAL */) {
        auto* sys = new QLabel(QString::fromStdString(e.message), chatContent_);
        sys->setObjectName("chat_system");
        sys->setTextFormat(Qt::PlainText);   // never interpret message as markup
        sys->setAlignment(Qt::AlignHCenter);
        sys->setWordWrap(true);
        chatLayout_->insertWidget(chatLayout_->count() - 1, sys);  // before stretch
        return;
    }

    auto* row = new QWidget(chatContent_);
    auto* rowLay = new QHBoxLayout(row);
    rowLay->setContentsMargins(0, 0, 0, 0);

    auto* bubble = new QFrame(row);
    bubble->setObjectName("chat_bubble");
    bubble->setProperty("self", e.isSelf);
    bubble->setMaximumWidth(320);
    auto* bLay = new QVBoxLayout(bubble);
    bLay->setContentsMargins(jefe::qt::ui::kGap, jefe::qt::ui::kGapTight,
                             jefe::qt::ui::kGap, jefe::qt::ui::kGapTight);
    bLay->setSpacing(2);

    const QString name = e.isSelf ? QStringLiteral("You")
                                  : QString::fromStdString(e.sender);
    auto* header = new QLabel(bubble);
    header->setObjectName("chat_header");
    header->setText(QString("<span style='color:%1'>%2</span> · %3")
                        .arg(colorToHex(e.color), name.toHtmlEscaped(),
                             QString::fromStdString(e.timeHHMM)));
    auto* msg = new QLabel(QString::fromStdString(e.message), bubble);
    msg->setObjectName("chat_message");
    msg->setTextFormat(Qt::PlainText);   // never interpret message as markup
    msg->setWordWrap(true);
    msg->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bLay->addWidget(header);
    bLay->addWidget(msg);

    if (e.isSelf) { rowLay->addStretch(1); rowLay->addWidget(bubble); }
    else          { rowLay->addWidget(bubble); rowLay->addStretch(1); }

    chatLayout_->insertWidget(chatLayout_->count() - 1, row);  // before stretch
}

// Builds one participantsList_ row (dot, name, rtt/kbps/path), updated in place
// by updateParticipantHealthRow; rebuilt only when the participant count changes.
QWidget* RemoteDialog_Qt::buildParticipantHealthRow(const QString& name) {
    auto* row = new QWidget();
    row->setObjectName("remote.health.participantRow");
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(jefe::qt::ui::kGapTight, 2, jefe::qt::ui::kGapTight, 2);
    lay->setSpacing(jefe::qt::ui::kGap);

    auto* dot = new QLabel(row);
    dot->setObjectName("remote.health.dot");
    dot->setFixedSize(9, 9);
    dot->setProperty(jefe::qt::ui::kDensityExemptProperty, true);   // painted, no text
    setDotColor(dot, kHealthGray);

    auto* nameLbl = new QLabel(name, row);
    nameLbl->setObjectName("remote.health.name");

    auto* rttLbl = new QLabel(row);
    rttLbl->setObjectName("remote.health.rtt");
    rttLbl->setMinimumWidth(46);

    auto* kbpsLbl = new QLabel(row);
    kbpsLbl->setObjectName("remote.health.kbps");
    kbpsLbl->setMinimumWidth(72);

    auto* pathLbl = new QLabel(row);
    pathLbl->setObjectName("remote.health.path");

    lay->addWidget(dot);
    lay->addWidget(nameLbl);
    lay->addStretch(1);
    lay->addWidget(rttLbl);
    lay->addWidget(kbpsLbl);
    lay->addWidget(pathLbl);
    return row;
}

// One lobby row. Nobody has connected yet (no PeerConnection or PeerId), so
// it carries identity and a decision, not health.
QWidget* RemoteDialog_Qt::buildPendingJoinerRow(
    const jefe::qt::RemotePendingJoiner& p) {
    const QString joinerId = QString::fromStdString(p.joinerId);

    auto* row = new QWidget();
    row->setObjectName("remote.pending.row");
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(jefe::qt::ui::kGapTight, 2, jefe::qt::ui::kGapTight, 2);
    lay->setSpacing(jefe::qt::ui::kGapTight);

    auto* dot = new QLabel(row);
    dot->setObjectName("remote.pending.dot");
    dot->setFixedSize(9, 9);
    dot->setProperty(jefe::qt::ui::kDensityExemptProperty, true);   // painted, no text
    setDotColor(dot, kHealthWarn);   // amber: waiting

    auto* nameLbl = new QLabel(row);
    nameLbl->setObjectName("remote.pending.name");
    // PLAIN TEXT, always: displayName is a string a stranger chose.
    nameLbl->setTextFormat(Qt::PlainText);
    const QString shownName = p.displayName.empty() ? QStringLiteral("No name")
                                                    : QString::fromStdString(p.displayName);

    // The email is the only trustworthy part of a knock; an unverified joiner
    // can type any name, so the rest is marked "(not signed in)".
    auto* whoLbl = new QLabel(row);
    whoLbl->setObjectName("remote.pending.identity");
    whoLbl->setTextFormat(Qt::PlainText);
    // The words carry it (an email, or "Not signed in"); the colour only repeats it.
    QString who = QStringLiteral("Not signed in");
    if (p.verified && !p.email.empty()) {
        const QString email = QString::fromStdString(p.email);
        who = email;
        whoLbl->setToolTip("Signed in as " + email);
        whoLbl->setStyleSheet(QString("color: %1;").arg(kHealthGood));
    } else {
        whoLbl->setToolTip("This name was typed by the person asking to join");
        whoLbl->setStyleSheet("color: #a0a0a0;");
    }

    auto* admit = new QPushButton(QStringLiteral("Admit"), row);
    admit->setObjectName("remote.pending." + joinerId + ".admit");
    admit->setProperty("accent", true);
    jefe::qt::ui::useWidgetRect(admit);
    auto* deny = new QPushButton(QStringLiteral("Deny"), row);
    jefe::qt::ui::useWidgetRect(deny);

    // Name over identity, both elided to what the list leaves beside the
    // buttons, so a long name or email never widens the dock.
    const int textW = std::max(60, participantsList_->viewport()->width() - 2 * jefe::qt::ui::kGapTight -
                                       9 - 3 * jefe::qt::ui::kGapTight - admit->sizeHint().width() -
                                       deny->sizeHint().width() - 4);
    nameLbl->setText(nameLbl->fontMetrics().elidedText(shownName, Qt::ElideRight, textW));
    if (nameLbl->text() != shownName) nameLbl->setToolTip(shownName);
    whoLbl->setText(whoLbl->fontMetrics().elidedText(who, Qt::ElideMiddle, textW));
    for (QLabel* l : {nameLbl, whoLbl}) {
        l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        l->setProperty(jefe::qt::ui::kDensityElidedProperty, true);
    }
    auto* textCol = new QVBoxLayout();
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(0);
    textCol->addWidget(nameLbl);
    textCol->addWidget(whoLbl);
    deny->setObjectName("remote.pending." + joinerId + ".deny");

    const std::string id = p.joinerId;
    // Disable BOTH buttons on the first click: the row survives until the next
    // refresh, and a second click would decide a joiner no longer pending.
    auto decide = [this, id, admit, deny](bool yes) {
        admit->setEnabled(false);
        deny->setEnabled(false);
        jefe::qt::remoteDecideJoiner(id, yes);
        refreshConnectionState();
    };
    connect(admit, &QPushButton::clicked, this, [decide]{ decide(true); });
    connect(deny,  &QPushButton::clicked, this, [decide]{ decide(false); });

    lay->addWidget(dot);
    lay->addLayout(textCol, /*stretch*/ 1);
    lay->addWidget(admit);
    lay->addWidget(deny);
    return row;
}

// Refreshes one row's dot/rtt/kbps/path in place. `hasStats` false means no
// matching remotePeerStats() entry: render a gray row, never fabricate numbers.
void RemoteDialog_Qt::updateParticipantHealthRow(QWidget* row, bool hasStats,
                                                  bool connected, long rttMs,
                                                  double kbps, const QString& path) {
    auto* dot    = row->findChild<QLabel*>("remote.health.dot");
    auto* rttLbl = row->findChild<QLabel*>("remote.health.rtt");
    auto* kbpsLbl= row->findChild<QLabel*>("remote.health.kbps");
    auto* pathLbl= row->findChild<QLabel*>("remote.health.path");
    if (!dot || !rttLbl || !kbpsLbl || !pathLbl) return;

    if (!hasStats) {
        setDotColor(dot, kHealthGray);
        rttLbl->clear();
        kbpsLbl->clear();
        pathLbl->clear();
        return;
    }

    // Path badge + dot color: direct=green, relay=amber, n/a/unknown=gray.
    // RakNet ("n/a") and not-yet-connected peers show "connected"/"—".
    const bool isDirect = (path == "direct");
    const bool isRelay  = (path == "relay" || path == "relay (TURN)");
    const QString dotColor = isDirect ? kHealthGood : isRelay ? kHealthWarn : kHealthGray;
    setDotColor(dot, dotColor);

    if (!isDirect && !isRelay) {
        // "n/a" (RakNet) or an unresolved path: no WebRTC stats to show.
        rttLbl->clear();
        kbpsLbl->clear();
        pathLbl->setText(connected ? "connected" : "—");
        pathLbl->setStyleSheet("color: #a0a0a0;");
        return;
    }

    // RTT color (§3): green <100ms, amber >=100ms, gray if unknown (<0).
    QString rttColor = QStringLiteral("#a0a0a0");
    if (rttMs >= 0) rttColor = (rttMs < 100) ? kHealthGood : kHealthWarn;
    rttLbl->setText(rttMs >= 0 ? QString("%1ms").arg(rttMs) : QStringLiteral("—"));
    rttLbl->setStyleSheet(QString("color:%1;").arg(rttColor));

    kbpsLbl->setText(kbps >= 0.0 ? QString("%1 kbps").arg(kbps, 0, 'f', 0)
                                 : QStringLiteral("—"));

    pathLbl->setText(isRelay ? "relay (TURN)" : "direct");
    pathLbl->setStyleSheet(QString("color:%1;").arg(dotColor));
}

// Session groups (the "parent" a session is hosted under). Settings persist
// per group, and every edit writes through (no OK/Apply on this panel).
void RemoteDialog_Qt::loadGroupIntoForm(const QString& name) {
    const jefe::qt::SessionGroup g = jefe::qt::loadSessionGroup(name);
    // Block signals: setting these programmatically would otherwise re-enter
    // saveFormIntoGroup() and write the group back mid-load.
    const QSignalBlocker b1(cloudKnockCheck_);
    const QSignalBlocker b2(cloudPasswordEdit_);
    const QSignalBlocker b3(cloudTimeoutSpin_);
    const QSignalBlocker b4(cloudMaxPeersSpin_);
    const QSignalBlocker b5(cloudHostNameEdit_);
    cloudKnockCheck_->setChecked(g.requireKnock);
    cloudPasswordEdit_->setText(g.password);
    cloudTimeoutSpin_->setValue(g.idleTimeoutMinutes);
    cloudMaxPeersSpin_->setValue(g.maxParticipants);
    if (!g.defaultSessionName.isEmpty())
        cloudHostNameEdit_->setText(g.defaultSessionName);
    jefe::qt::setActiveSessionGroup(name);
}

void RemoteDialog_Qt::saveFormIntoGroup() {
    if (cloudGroupCombo_ == nullptr) return;
    const QString name = cloudGroupCombo_->currentText();
    if (name.isEmpty()) return;
    jefe::qt::SessionGroup g = jefe::qt::loadSessionGroup(name);
    g.name = name;
    g.requireKnock = cloudKnockCheck_->isChecked();
    g.password = cloudPasswordEdit_->text();
    g.idleTimeoutMinutes = cloudTimeoutSpin_->value();
    g.maxParticipants = cloudMaxPeersSpin_->value();
    g.defaultSessionName = cloudHostNameEdit_->text().trimmed();
    jefe::qt::saveSessionGroup(g);
}

void RemoteDialog_Qt::onNewGroupClicked() {
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("New session group"),
        tr("Name (e.g. \"Client review\", \"Internal dailies\")"),
        QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (cloudGroupCombo_->findText(name) >= 0) {
        cloudGroupCombo_->setCurrentText(name);
        return;
    }
    // A new group starts from the CURRENT form, not from defaults: the common
    // case is "like this one, but for a different client".
    jefe::qt::SessionGroup g;
    g.name = name;
    g.requireKnock = cloudKnockCheck_->isChecked();
    g.password = cloudPasswordEdit_->text();
    g.idleTimeoutMinutes = cloudTimeoutSpin_->value();
    g.maxParticipants = cloudMaxPeersSpin_->value();
    jefe::qt::saveSessionGroup(g);
    cloudGroupCombo_->addItem(name);
    cloudGroupCombo_->setCurrentText(name);
}

jefe::qt::RemoteUiState RemoteDialog_Qt::currentUiState() const {
    // The override exists so --ui-preview can paint a state nothing is in,
    // WITHOUT stopping the render loop. There is exactly one painting path.
    return uiPreviewActive_ ? previewState_ : jefe::qt::remoteUiState();
}

void RemoteDialog_Qt::clearUiPreview() {
    if (!uiPreviewActive_) return;
    uiPreviewActive_ = false;
    // Drop the sample pending rows; the real ones come from the coordinator.
    if (participantsList_ != nullptr) participantsList_->clear();
    rosterEverBuilt_ = false;   // forces a full rebuild from real state
    shownRosterSig_.clear();
    pendingRowCount_ = 0;
    announcedKnocks_.clear();
    shownStatusText_.clear();   // force the status label to repaint
}

void RemoteDialog_Qt::refreshCreditsVisibility(bool hosting) {
    if (creditsLabel_ == nullptr) return;
    // Host-only AND hosting-only. A remote participant never sees a balance.
    creditsLabel_->setVisible(hosting);
}

// --ui-preview: fills the Cloud result block and participants list with sample
// data so layouts can be judged without a coordinator. Nothing here is wired.
void RemoteDialog_Qt::clickHostOnCloud() {
    if (cloudToggle_ != nullptr) cloudToggle_->click();   // select the Cloud tab
    if (cloudHostBtn_ != nullptr) cloudHostBtn_->click();
}

void RemoteDialog_Qt::clickJoinWithCode(const QString& code) {
    if (joinToggle_ != nullptr) joinToggle_->click();
    if (joinModeCodeRadio_ != nullptr) joinModeCodeRadio_->setChecked(true);
    if (joinCodeEdit_ != nullptr) joinCodeEdit_->setText(code);
    if (connectClientBtn_ != nullptr) connectClientBtn_->click();
}

void RemoteDialog_Qt::applyUiPreviewKnocking() {
    previewState_ = jefe::qt::RemoteUiState{};
    previewState_.phase = jefe::qt::RemotePhase::Knocking;
    previewState_.statusText = "Waiting for the host to let you in…";
    previewState_.sessionCode = "JEFE-6ZDN";
    previewState_.inSession = false;
    previewState_.isHost = false;
    uiPreviewActive_ = true;

    if (joinToggle_ != nullptr) joinToggle_->setChecked(true);
    if (hostToggle_ != nullptr) hostToggle_->setChecked(false);
    if (cloudToggle_ != nullptr) cloudToggle_->setChecked(false);
    if (joinCodeEdit_ != nullptr) joinCodeEdit_->setText("JEFE-6ZDN");

    // Backdate the stamp so the elapsed readout shows a real duration rather
    // than "Just asked".
    knockStartedMs_ = QDateTime::currentMSecsSinceEpoch() - 47000;
    refreshConnectionState();
}

void RemoteDialog_Qt::applyUiPreview() {
    // Describe the state once and let the normal render path paint it; the
    // refresh timer reads this instead of the live managers.
    previewState_ = jefe::qt::RemoteUiState{};
    previewState_.phase = jefe::qt::RemotePhase::HostingCloud;
    previewState_.statusText =
        "PREVIEW — sample data (not a real session) · 2 waiting to join";
    previewState_.sessionCode = "JEFE-6ZDN";
    previewState_.inSession = true;
    previewState_.isHost = true;
    previewState_.showCredits = true;
    // Sample knocks: one verified, one not. They go through the same builder as
    // the live path, so the preview reviews the real widget.
    {
        jefe::qt::RemotePendingJoiner a;
        a.joinerId = "preview-1";
        a.displayName = "Alice Rivera";
        a.email = "alice@studio.com";
        a.verified = true;
        jefe::qt::RemotePendingJoiner b;
        b.joinerId = "preview-2";
        b.displayName = "someone";
        previewState_.pending = { std::move(a), std::move(b) };
    }
    uiPreviewActive_ = true;

    // Cloud tab, hosting state.
    cloudToggle_->setChecked(true);
    hostToggle_->setChecked(false);
    joinToggle_->setChecked(false);
    hostForm_->setVisible(false);
    cloudForm_->setVisible(true);
    joinForm_->setVisible(false);

    // Sample values only: block the write-through so the preview never saves
    // them into a session group in the user's settings.
    const QSignalBlocker pb1(cloudGroupCombo_);
    const QSignalBlocker pb2(cloudKnockCheck_);
    const QSignalBlocker pb3(cloudTimeoutSpin_);
    const QSignalBlocker pb4(cloudMaxPeersSpin_);
    const QSignalBlocker pb5(cloudHostNameEdit_);

    // Two groups, so the "parent" relationship is visible rather than implied
    // by a single-item combo.
    if (cloudGroupCombo_->findText("Client review") < 0)
        cloudGroupCombo_->addItem("Client review");
    if (cloudGroupCombo_->findText("Internal dailies") < 0)
        cloudGroupCombo_->addItem("Internal dailies");
    cloudGroupCombo_->setCurrentText("Client review");

    cloudHostNameEdit_->setText("Reel 3 grade review");
    cloudKnockCheck_->setChecked(true);
    cloudTimeoutSpin_->setValue(30);
    cloudMaxPeersSpin_->setValue(6);
    cloudSessionCodeEdit_->setText("JEFE-6ZDN");
    cloudCopyBtn_->setEnabled(true);
    cloudAccountLabel_->setText("reviewer@example.com");
    cloudResultBox_->setVisible(true);

    // Credits in the header, host-only. Same HH:MM:SS as the admin console,
    // and the same unit credits are stored and charged in.
    refreshCreditsVisibility(/*hosting*/ true);
    creditsLabel_->setText("00:59:57 credits");

    // Show the session view so the participants list is visible at all.
    if (sessionBox_) sessionBox_->setVisible(true);
    if (connectPanel_) connectPanel_->setVisible(true);
    setDotColor(statusDot_, kHealthGood);
}
