//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|
// $Id: auintro.cpp,v 1.50 2022/04/12 18:37:04 daveh Exp $
// Copyright (c) 2022 Hazeron Freehold LLC
// All rights reserved.
//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

#include "auintro.h"
//
#include "auapp.h"
#include "auglobal.h"
#include "aulogincomm.h"
#include "AuMsgDialog.h"
#include "dgdata.h"
#include <QCheckBox>
#include <QEventLoop>
#include <QGroupBox>
#include <QCryptographicHash>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStackedLayout>
#include <QToolButton>

AuIntro::AuIntro(QWidget* parent) : AuIntroBase(parent)
{
	SetSplashImage(QImage(":data/Splash.png"));
	//SetSplashMovie(QUrl("ShieldHits.mp4"));

	m_HasInfo = false;
	m_msgDialog = 0;
#if defined(INTRO_SOLO_TOO)
	m_Solo = false;
#endif
	m_WaitTime.start();

	m_Pages = new QStackedLayout();

	// Launch page
	m_LaunchPage = new AuIntroLaunch(this);
	connect(m_LaunchPage, SIGNAL(LaunchDesigner()), SIGNAL(LaunchDesigner()));
	connect(m_LaunchPage, SIGNAL(LaunchLogin()), SLOT(LaunchLogin()));
#if defined(INTRO_SOLO_TOO)
	connect(m_LaunchPage, SIGNAL(LaunchSolitaire()), SLOT(LaunchSolo()));
#endif

	// Login page
	m_LoginPage = new AuIntroLogin(this);
	connect(m_LoginPage, &AuIntroLogin::LoginStarted, this, &AuIntro::ShowLoginMsg);
	connect(m_LoginPage, &AuIntroLogin::LoginFailed, this, &AuIntro::HideWaitInfoMsg);
	connect(m_LoginPage, SIGNAL(LoginOk()), SLOT(LoggedIn()));
	connect(m_LoginPage, SIGNAL(Back()), SLOT(LoginBack()));

	// Avatar selection page
	m_ChooseAvatarPage = new AuIntroChooseAvatar(this);
	connect(m_ChooseAvatarPage, &AuIntroChooseAvatar::FirstFrameDisplayed, this, [this]()
	{
		if(m_Pages->currentIndex() == m_ChooseAvatarIdx && auApp->RunState() == AuApp::LoggedInInit)
			HideWaitInfoMsg();
	});
	connect(m_ChooseAvatarPage, SIGNAL(NewAvatarDNA3(int)), SLOT(NewAvatarDNA3(int)));
	connect(m_ChooseAvatarPage, SIGNAL(NewAvatarDNA4(int)), SLOT(NewAvatarDNA4(int)));
	connect(m_ChooseAvatarPage, SIGNAL(AvatarLogin(AuId)), SLOT(ExistingAvatarLogin(AuId)));
	connect(m_ChooseAvatarPage, &AuIntroChooseAvatar::LogoutRequested, this, &AuIntro::Logout);

#if defined(INTRO_SOLO_TOO)
	// Solo avatar selection page
	m_SoloAvatarPage = new AuIntroSoloAvatar(this);
	connect(m_SoloAvatarPage, SIGNAL(NewAvatarDNA3(int)), SLOT(NewAvatarDNA3(int)));
	connect(m_SoloAvatarPage, SIGNAL(NewAvatarDNA4(int)), SLOT(NewAvatarDNA4(int)));
	connect(m_SoloAvatarPage, SIGNAL(AvatarLogin(AuId)), SLOT(ExistingAvatarLogin(AuId)));
#endif

	// Avatar creation page
	m_CreateAvatarPage = new AuIntroCreateAvatar(this);
	connect(m_CreateAvatarPage, SIGNAL(Back()), SLOT(NewAvatarBack()));
	connect(m_CreateAvatarPage, SIGNAL(NewAvatarLogin(int)), SLOT(NewAvatarLogin(int)));

	// Avatar creation page
	m_CreateAvatar4Page = new AuIntroCreateAvatar4(this);
	connect(m_CreateAvatar4Page, SIGNAL(Back()), SLOT(NewAvatarBack()));
	connect(m_CreateAvatar4Page, SIGNAL(NewAvatarLogin(int)), SLOT(NewAvatarLogin(int)));

	int idx = 0;
	m_Pages->addWidget(m_LaunchPage);
	m_LaunchIdx = idx++;
	m_Pages->addWidget(m_LoginPage);
	m_LoginIdx = idx++;
	m_Pages->addWidget(m_ChooseAvatarPage);
	m_ChooseAvatarIdx = idx++;
#if defined(INTRO_SOLO_TOO)
	m_Pages->addWidget(m_SoloAvatarPage);
	m_SoloAvatarIdx = idx++;
#endif
	m_Pages->addWidget(m_CreateAvatarPage);
	m_CreateAvatarIdx = idx++;
	m_Pages->addWidget(m_CreateAvatar4Page);
	m_CreateAvatar4Idx = idx++;

	// Keep the utility buttons outside the page stack so they survive Play/Back navigation.
	QWidget* utilityFooter = new QWidget(this);

	QToolButton* hazeronButton = new QToolButton(utilityFooter);
	hazeronButton->setAutoRaise(true);
	hazeronButton->setIcon(QIcon(QPixmap(":data/SoHLogo256.png").scaled(64,64,Qt::KeepAspectRatio,Qt::SmoothTransformation)));
	hazeronButton->setIconSize(QSize(64,64));
	hazeronButton->setToolTip(QObject::tr("<html><b>About <i>%1</i>...</b><br>"
				"Shows information about the <i>%1</i> program."
				"</html>").arg(g_Au.ApplicationName()));
	connect(hazeronButton, SIGNAL(clicked()), SIGNAL(HelpAbout()));

	QToolButton* fullScreenButton = new QToolButton(utilityFooter);
	fullScreenButton->setAutoRaise(true);
	fullScreenButton->setIcon(QIcon(QPixmap(":data/ToggleFull.png").scaled(16,16,Qt::KeepAspectRatio,Qt::SmoothTransformation)));
	fullScreenButton->setIconSize(QSize(16,16));
	fullScreenButton->setToolTip(QObject::tr("<html><b>Toggle Full Screen Mode</b><br>"
				"Switches between <i>full screen</i> and <i>window</i> modes."
				"</html>"));
	connect(fullScreenButton, SIGNAL(clicked()), SIGNAL(ToggleFullScreen()));

	QToolButton* settingsButton = new QToolButton(utilityFooter);
	settingsButton->setAutoRaise(true);
	settingsButton->setIcon(QIcon(QPixmap(":data/Settings.png").scaled(16,16,Qt::KeepAspectRatio,Qt::SmoothTransformation)));
	settingsButton->setIconSize(QSize(16,16));
	settingsButton->setToolTip(QObject::tr("<html><b>Settings...</b><br>"
				"Shows the <i>Settings</i> window to change settings that affect the <i>%1</i> program."
				"</html>").arg(g_Au.ApplicationName()));
	connect(settingsButton, SIGNAL(clicked()), SIGNAL(ToggleSettingsUI()));

	QToolButton* exitButton = new QToolButton(utilityFooter);
	exitButton->setAutoRaise(true);
	exitButton->setIcon(QIcon(QPixmap(":data/ExitGame.png").scaled(12,12,Qt::KeepAspectRatio,Qt::SmoothTransformation)));
	exitButton->setIconSize(QSize(12,12));
	exitButton->setToolTip(QObject::tr("<b>Exit</b><br>"
				"Exits the <i>%1</i> program.").arg(g_Au.ApplicationName()));
	connect(exitButton, SIGNAL(clicked()), SIGNAL(ExitGame()));

	QHBoxLayout* alay = new QHBoxLayout;
	alay->addStretch();
	alay->addWidget(fullScreenButton);
	alay->addWidget(hazeronButton);
	alay->addWidget(settingsButton);
	alay->addStretch();

	QHBoxLayout* xlay = new QHBoxLayout;
	xlay->addStretch();
	xlay->addWidget(exitButton);
	xlay->addStretch();

	QVBoxLayout* footerLayout = new QVBoxLayout(utilityFooter);
	footerLayout->addLayout(alay);
	footerLayout->addLayout(xlay);

	// Avatar pages have their own utility controls.
	connect(m_Pages, &QStackedLayout::currentChanged, utilityFooter, [this, utilityFooter](int index)
	{
		utilityFooter->setVisible(index == m_LaunchIdx || index == m_LoginIdx);
	});
	utilityFooter->setVisible(m_Pages->currentIndex() == m_LaunchIdx || m_Pages->currentIndex() == m_LoginIdx);

	QVBoxLayout* lay = new QVBoxLayout();
	lay->addLayout(m_Pages, 1);
	lay->addWidget(utilityFooter);
	lay->setMargin(0);
	lay->setSpacing(2);
	setLayout(lay);

	QTimer* timer = new QTimer(this);
	connect(timer, SIGNAL(timeout()), SLOT(TimerUpdate()));
	timer->start(66);
}

AuIntro::~AuIntro()
{
}

void AuIntro::keyPressEvent(QKeyEvent* e)
{
	if(e->key() == Qt::Key_Escape && m_Pages->currentIndex() == m_LoginIdx)
	{
		LoginBack();
		e->accept();
		return;
	}
	AuIntroBase::keyPressEvent(e);
}

void AuIntro::LoggedIn()
{
	ShowWaitMessage(tr("Getting Game Data"));
	emit LoginOk();
}

void AuIntro::Logout()
{
	if(m_Pages->currentIndex() != m_ChooseAvatarIdx || auApp->RunState() != AuApp::LoggedInInit)
		return;

	auApp->Logout();
	m_HasInfo = false;
	HideWaitInfoMsg();
	m_LoginPage->ResetLogin();
	LaunchLogin();
}

void AuIntro::SetAccountInfo()
{
	if(m_HasInfo)
		return;
	m_HasInfo = true;

	// Make the avatar selection page current.
	m_ChooseAvatarPage->SetAccountInfo();
	m_Pages->setCurrentIndex(m_ChooseAvatarIdx);
}

void AuIntro::ShowWaitInfoMsg()
{
	if(!m_msgDialog || m_msgDialog->isHidden())
		ShowWaitMessage(tr("Getting Game Data"));
}

void AuIntro::ShowWaitMessage(const QString& message)
{
	if(!m_msgDialog)
		m_msgDialog = new AuMsgDialog(this);
	m_msgDialog->SetMessage(0, message);
	m_msgDialog->show();
}

void AuIntro::ShowLoginMsg()
{
	ShowWaitMessage(tr("Logging In"));
	// Paint the message before synchronous authentication blocks the UI thread.
	auApp->processEvents(QEventLoop::ExcludeUserInputEvents);
	m_msgDialog->repaint();
}

void AuIntro::HideWaitInfoMsg()
{
	if(m_msgDialog)
		m_msgDialog->hide();
}

void AuIntro::paintEvent(QPaintEvent* pe)
{
	if(m_msgDialog)
	{
		int iWaitTime = m_WaitTime.isValid() ? m_WaitTime.elapsed() : -1;
		if(iWaitTime < 0 || iWaitTime > 200)
		{
			m_WaitTime.restart();
			m_msgDialog->StepNext();
		}
	}
	AuIntroBase::paintEvent(pe);
}

void AuIntro::TimerUpdate()
{
	if(!isVisible())
	{
		// Insure the little message dialog does not remain visible.
		if(m_msgDialog)
			m_msgDialog->hide();
		return;
	}

	update();
	if(m_Pages->currentIndex() == m_ChooseAvatarIdx)
		m_ChooseAvatarPage->UpdateGL();
	else if(m_Pages->currentIndex() == m_CreateAvatarIdx)
		m_CreateAvatarPage->UpdateGL();
	else if(m_Pages->currentIndex() == m_CreateAvatar4Idx)
		m_CreateAvatar4Page->UpdateGL();
#if defined(INTRO_SOLO_TOO)
	else if(m_Pages->currentIndex() == m_SoloAvatarIdx)
		m_SoloAvatarPage->UpdateGL();
#endif
}

void AuIntro::LoginBack()
{
	m_Pages->setCurrentIndex(m_LaunchIdx);
}

void AuIntro::NewAvatarBack()
{
#if defined(INTRO_SOLO_TOO)
	if(m_Solo)
		m_Pages->setCurrentIndex(m_SoloAvatarIdx);
	else
#endif
		m_Pages->setCurrentIndex(m_ChooseAvatarIdx);
}

void AuIntro::NewAvatarDNA3(int index)
{
	m_Pages->setCurrentIndex(m_CreateAvatarIdx);
	m_CreateAvatarPage->SetAvatarIndex(index);
}

void AuIntro::NewAvatarDNA4(int index)
{
	m_Pages->setCurrentIndex(m_CreateAvatar4Idx);
	m_CreateAvatar4Page->SetAvatarIndex(index);
}

void AuIntro::NewAvatarLogin(int index)
{
	Q_UNUSED(index);
#if defined(INTRO_SOLO_TOO)
	if(m_Solo)
	{
		// Create the new solitaire mode universe.
		EnterNewAvatar();
		const DgData& gd = g_Au.LockDataForRead();
        AuId idUnit = gd.ClientUnitId();    // Id of unit the player will be controlling.
        g_Au.UnlockData();
		emit AvatarSolo(idUnit);
	}
	else
#endif
		emit AvatarLogin(AuId(0));
}

void AuIntro::ExistingAvatarLogin(AuId avatarId)
{
	if(m_msgDialog)
	{
		m_msgDialog->SetMessage(1, tr("Entering Hazeron"));
		m_msgDialog->show();
	}
#if defined(INTRO_SOLO_TOO)
	if(m_Solo)
		emit AvatarSolo(avatarId);
	else
#endif
		emit AvatarLogin(avatarId);
}

void AuIntro::EnterNewAvatar()
{
	if(m_msgDialog)
	{
		m_msgDialog->SetMessage(1, tr("Entering Hazeron"));
		m_msgDialog->show();
	}
	if(m_Pages->currentIndex() == m_CreateAvatarIdx)
		m_CreateAvatarPage->EnterNewAvatar();
	else
		m_CreateAvatar4Page->EnterNewAvatar();
}

void AuIntro::EmpireDataReceived()
{
	emit m_CreateAvatarPage->EmpireDataReceived();
	emit m_CreateAvatar4Page->EmpireDataReceived();
}

void AuIntro::LaunchLogin()
{
#if defined(INTRO_SOLO_TOO)
	m_Solo = false;
#endif
	m_CreateAvatarPage->SetSolo(false);
	m_CreateAvatar4Page->SetSolo(false);
	m_Pages->setCurrentIndex(m_LoginIdx);
}

#if defined(INTRO_SOLO_TOO)
void AuIntro::LaunchSolo()
{
	m_Solo = true;
	g_Au.SetMode(AuGlobal::SceneSolo);	// So atoms will know we're solo when loading the ether from a file.
	m_CreateAvatarPage->SetSolo(true);
	m_CreateAvatar4Page->SetSolo(true);
	m_SoloAvatarPage->SetAccountInfo();
	m_Pages->setCurrentIndex(m_SoloAvatarIdx);
}
#endif

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

AuIntroLaunch::AuIntroLaunch(AuIntro* parent) : QWidget(parent)
{
	QToolButton* loginButton = new QToolButton(this);
	loginButton->setIcon(QIcon(QPixmap(":data/HazeronStart.png").scaled(256,144,Qt::KeepAspectRatio,Qt::SmoothTransformation)));
	loginButton->setIconSize(QSize(256,144));
	loginButton->setToolTip(tr("<html><b>Play <i>%1</i>...</b><br>"
				"Plays <i>%1</i>, the MMO sandbox universe."
				"</html>").arg(g_Au.ApplicationName()));
	loginButton->setFocusPolicy(Qt::NoFocus);
	connect(loginButton, SIGNAL(clicked()), SIGNAL(LaunchLogin()));

	QToolButton* designerButton = new QToolButton(this);
	designerButton->setIcon(QIcon(":data/DesignerStart.png"));
	designerButton->setIconSize(QSize(128,72));
	designerButton->setToolTip(tr("<html><b>Design Studio...</b><br>"
				"Starts the <i>%1</i> design studio in solitaire architect mode. "
				"</html>").arg(g_Au.ApplicationName()));
	designerButton->setFocusPolicy(Qt::NoFocus);
	connect(designerButton, SIGNAL(clicked()), SIGNAL(LaunchDesigner()));

#if defined(INTRO_SOLO_TOO)
	QToolButton* soloButton = new QToolButton(this);
	soloButton->setIcon(QIcon(":data/HSSSmallCapsule.png"));
	soloButton->setIconSize(QSize(231,87));
	soloButton->setToolTip(QObject::tr("<html><b>Play <i>Hazeron Starship</i>...</b><br>"
				"Plays <i>Hazeron Starship</i>, the sandbox universe. "
				"</html>"));
	soloButton->setFocusPolicy(Qt::NoFocus);
	connect(soloButton, SIGNAL(clicked()), SIGNAL(LaunchSolitaire()));
#endif

	QVBoxLayout* lay = new QVBoxLayout(this);
	lay->addStretch(30);
	lay->addWidget(loginButton, 0, Qt::AlignHCenter);
#if defined(INTRO_SOLO_TOO)
	lay->addWidget(soloButton, 0, Qt::AlignHCenter);
#endif
	lay->addWidget(designerButton, 0, Qt::AlignHCenter);
	lay->addStretch(10);
}

//-+---+---+---+---+---+---+---+---+---|---+---+---+---+---+---+-==+---+---+---|---+---+---+---+---+---+---+---+---+---+---+---+---|

AuIntroLogin::AuIntroLogin(AuIntro* parent) : QWidget(parent)
{
	QString accountName = g_Au.Settings().readEntry("/Account/Name","");
	int savePassword = g_Au.Settings().readNumEntry("/Account/SavePass", 0);
	QString connect_target = g_Au.Settings().readEntry("/Account/Host","");
	QString password;
	if(savePassword)
		g_Au.Settings().readEntry("/Account/Password", m_PassCrypt);

	// Newly added connection target input field
	m_Host = new QLineEdit(connect_target, this);
	m_Host->setToolTip(QStringLiteral("Enter host/IP to connect to"));
	m_Host->setPlaceholderText("Enter IP/host");

	m_AccountName = new QLineEdit(accountName, this);
	m_AccountName->setToolTip(QObject::tr("<html><b>Account Name</b><br>"
				"Enter the name of the login account you created on the <i>%1</i> web site.</html>").arg(g_Au.ApplicationName()));

	m_Password = new QLineEdit(this);
	m_Password->setEchoMode(QLineEdit::Password);
	m_Password->setToolTip(QObject::tr("<html><b>Account Password</b><br>"
				"Enter the password for the login account you created on the <i>%1</i> web site.</html>").arg(g_Au.ApplicationName()));
	if(!m_PassCrypt.isEmpty())
		m_Password->setText("*");	// Put something into the password box to indicate it was restored.
	connect(m_Password, SIGNAL(textEdited(const QString&)), SLOT(PasswordEdited(const QString&)));

	m_SavePassword = new QCheckBox(tr("Save Password"), this);
	m_SavePassword->setToolTip(QObject::tr("<html><b>Save Password</b><br>"
				"Chooses to remember or forget your password when the <b>Login</b> button is pressed.<br>"
				"%1 Check this control to store your password for fast login next time.<br>"
				"%1 Uncheck this control to erase your password from local storage."
				"</html>").arg(g_Au.MiddleDotSymbol()));
	if(savePassword)
		m_SavePassword->setChecked(true);

	m_Login = new QPushButton(tr("Login"), this);
	m_Login->setAutoDefault(true);
	m_Login->setDefault(true);
	m_Login->setToolTip(QObject::tr("<html><b>Login</b><br>"
				"Requests access to the <i>%1</i> game by sending the name and password to the server.</html>").arg(g_Au.ApplicationName()));
	connect(m_Login, SIGNAL(clicked()), SLOT(Login()));
	connect(m_Host, &QLineEdit::returnPressed, m_Login, &QPushButton::click);
	connect(m_AccountName, &QLineEdit::returnPressed, m_Login, &QPushButton::click);
	connect(m_Password, &QLineEdit::returnPressed, m_Login, &QPushButton::click);

	QToolButton* backButton = new QToolButton(this);
	backButton->setAutoRaise(true);
	backButton->setIcon(QIcon(QPixmap(":data/hazLeftArrow.png").scaled(12,12,Qt::KeepAspectRatio,Qt::SmoothTransformation)));
	backButton->setIconSize(QSize(12,12));
	backButton->setToolTip(QObject::tr("<b>Back</b><br>"
				"Returns to the <i>%1</i> entry screen.").arg(g_Au.ApplicationName()));
	connect(backButton, SIGNAL(clicked()), SIGNAL(Back()));

	QHBoxLayout* play = new QHBoxLayout;
	play->addWidget(m_Password);
	play->addWidget(m_SavePassword);

	QHBoxLayout* blay = new QHBoxLayout;
	blay->addWidget(m_Login);
	blay->setMargin(0);
	blay->setSpacing(2);

	QVBoxLayout* glay = new QVBoxLayout;
	glay->addWidget(m_Host);
	glay->addWidget(m_AccountName);
	glay->addLayout(play);
	glay->addLayout(blay);
	QGroupBox* group = new QGroupBox(tr("Login"));
	group->setLayout(glay);

	// Build the final layout.
	QGridLayout* lay = new QGridLayout;
	int row=1;
	lay->addWidget(backButton, row,2);
	row++;
	lay->addWidget(group, row,1, 1,2);
	row++;
	lay->setRowStretch(0, 15);
	lay->setRowStretch(row, 15);
	lay->setColumnStretch(0, 1);
	lay->setColumnStretch(3, 1);
	setLayout(lay);
}

AuIntroLogin::~AuIntroLogin()
{
}

void AuIntroLogin::ResetLogin()
{
	m_Login->setEnabled(true);
}

void AuIntroLogin::PasswordEdited(const QString& password)
{
	// Put password into a byte array.
	QByteArray passBytes;
	passBytes.append(password.toUtf8());

	// Create a SHA-1 hash from the password.
	QCryptographicHash passHash(QCryptographicHash::Sha1);
	passHash.addData(passBytes);
	m_PassCrypt = passHash.result();
}

void AuIntroLogin::Login()
{
	QString acctName = m_AccountName->text();
	QString hostName = m_Host->text().trimmed();
	if(g_Au.m_LogMessages & LOG_ConnectDisconnect)
		g_Au.Log(g_Au.CacheApp() + "/soh.txt", QString("Intro: Login '%1' passcrypt %2").arg(acctName).arg(m_PassCrypt.isEmpty()));
	if(acctName.isEmpty())
		return;	// Blank name is not allowed.

	if(m_PassCrypt.isEmpty())
		return;

	bool savePass = false;
	if(m_SavePassword && m_SavePassword->checkState() == Qt::Checked)
		savePass = true;

	// Save last attempted name.
	g_Au.Settings().writeEntry("/Account/Name", acctName);
	g_Au.Settings().writeEntry("/Account/Host", hostName);
	g_Au.Settings().writeEntry("/Account/SavePass", savePass?1:0);
	if(savePass)
		g_Au.Settings().writeEntry("/Account/Password", m_PassCrypt);
	else
	{
		QByteArray emptyArray;
		g_Au.Settings().writeEntry("/Account/Password", emptyArray);
	}

	if (!hostName.isEmpty()) {
		g_Au.SetLoginMaster(hostName);
		g_Au.SetMailMaster(hostName);
		g_Au.SetSceneMaster(hostName);
		if (g_Au.m_LogMessages & LOG_ConnectDisconnect) {
    		g_Au.Log(g_Au.CacheApp() + "/soh.txt", QString("Setting LoginMaster, MailMaster, and SceneMaser to host %1").arg(hostName));
		}
	}

	// Disable controls while waiting to login.
	m_Host->setEnabled(false);
	m_AccountName->setEnabled(false);
	m_Password->setEnabled(false);
	m_SavePassword->setEnabled(false);
	m_Login->setEnabled(false);

	emit LoginStarted();
	AuLoginComm logincomm;
	int result = logincomm.Login(acctName, m_PassCrypt);
	if(result != 0)
		emit LoginFailed();

	// Enable controls now that we have the login result.
	m_Host->setEnabled(true);
	m_AccountName->setEnabled(true);
	m_Password->setEnabled(true);
	m_SavePassword->setEnabled(true);
	switch(result)
	{
	case 0:	// Login ok
		{
			//qDebug() << "AuIntroLogin::Login ok setting global mode to SceneClient";
			g_Au.SetMode(AuGlobal::SceneClient);	// Switch client mode to multi player.
			// We store the name and password locally for use in db lookups (contacts)
			DgData& gd = g_Au.LockDataForWrite();
			gd.SetAcctName(acctName);
			gd.SetAcctPassCrypt(m_PassCrypt);
			g_Au.UnlockData();
			emit LoginOk();
		}
		break;

	case 1:	// Error.
		// Servers down?
		{
			m_Login->setEnabled(true);
			QString msg = tr("<html><b>Login Error</b><p>"
					"An error occurred while attempting to log in.<p>"
					"Tips:<br>"
					"%1 Check your network connection.<br>"
					"%1 Check server status on our web site.<br>"
					"%1 Run the <i>Shores of Hazeron Launcher</i> to update your files.<br>"
					"%1 If that doesn't work, "
					"download and install the latest <i>Shores of Hazeron Launcher</i> and try again."
					"</html>")
				.arg(g_Au.MiddleDotSymbol());
			QMessageBox mb(QMessageBox::NoIcon, g_Au.ApplicationName(), msg, QMessageBox::Cancel, this);
			mb.setIconPixmap(QPixmap(auApp->Icon32()));
			QAbstractButton* openStatus = mb.addButton(tr("Open Server Status Web Page"),
					QMessageBox::ActionRole);
			QAbstractButton* openDownloads = mb.addButton(tr("Open Downloads Web Page"),
					QMessageBox::ActionRole);
			mb.exec();
			if(mb.clickedButton() == openStatus)
			{
				QUrl url("https://www.hazeron.com/status.php");
				QDesktopServices::openUrl(url);
			}
			else if(mb.clickedButton() == openDownloads)
			{
				QUrl url("https://www.hazeron.com/downloads.php");
				QDesktopServices::openUrl(url);
			}
		}
		break;

	case 2:	// Login failure probably due to bad password or disabled login account.
		{
			m_Login->setEnabled(true);
			QString msg = tr("<html><b>Login Failure</b><p>"
					"Login attempt failed. Please try again.<p>"
					"Tips:<br>"
					"%1 Double check your login account name and password.<br>"
					"%1 They are case sensitive; check <b>Caps Lock</b>.<br>"
					"%1 Your login account name is usually not the same as your avatar's screen name."
					"</html>")
				.arg(g_Au.MiddleDotSymbol());
			QMessageBox mb(QMessageBox::NoIcon, g_Au.ApplicationName(), msg, QMessageBox::Cancel, this);
			mb.setIconPixmap(QPixmap(auApp->Icon32()));
			mb.exec();
		}
		break;

	case 3:	// Incorrect software version.
		{
			QString msg = tr("<html><b>Version Mismatch</b><p>"
					"This program's version is incompatible with the server.<p>"
					"Tips:<br>"
					"%1 Run the <i>Shores of Hazeron Launcher</i> to update your files.<br>"
					"%1 If that doesn't work, "
					"download and install the latest <i>Shores of Hazeron Launcher</i> and try again."
					"</html>")
				.arg(g_Au.MiddleDotSymbol());
			QMessageBox mb(QMessageBox::NoIcon, g_Au.ApplicationName(), msg, QMessageBox::Cancel, this);
			mb.setIconPixmap(QPixmap(auApp->Icon32()));
			QAbstractButton* openDownloads = mb.addButton(tr("Open Downloads Web Page"),
					QMessageBox::ActionRole);
			mb.exec();
			if(mb.clickedButton() == openDownloads)
			{
				// Thanks Qt for making this one so easy.
				QUrl url("https://www.hazeron.com/downloads.php");
				QDesktopServices::openUrl(url);
			}
		}
		break;

	case 6:	// Account locked
		{
			m_Login->setEnabled(true);
			QString msg = tr("<html><b>Account Locked</b><p>"
					"The account is locked. "
					"Contact Hazeron Freehold to unlock the account. "
					"</html>");
			QMessageBox mb(QMessageBox::NoIcon, g_Au.ApplicationName(), msg, QMessageBox::Cancel, this);
			mb.setIconPixmap(QPixmap(auApp->Icon32()));
			QAbstractButton* openLink = mb.addButton(tr("Open Hazeron Freehold Web Page"), QMessageBox::ActionRole);
			mb.exec();
			if(mb.clickedButton() == openLink)
			{
				// Thanks Qt for making this one so easy.
				QUrl url("https://Hazeron.com/");
				QDesktopServices::openUrl(url);
			}
		}
		break;
	}
}
