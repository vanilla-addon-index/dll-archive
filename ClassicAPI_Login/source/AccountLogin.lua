-- Saved-account login.
--
-- With ClassicAPI, the login screen lists the accounts that have cached
-- credentials on this realmlist (C_Login.GetCachedCredentials). Selecting one
-- fills the account name and hides the password field, and Login then uses
-- C_Login.CachedLogin. A typed password goes to C_Login.Login as the edit box
-- itself, so the password never becomes a Lua string.
--
-- ClassicAPI caches an account after a typed login succeeds, and only when
-- that login remembered the account name (SetSavedAccountName, which the
-- AccountLoginSaveAccountName check box controls). It caches the hash that
-- the login server accepts, not the password. C_Login.GetLastLoginTime gives
-- each account's "Last logged in" line.
--
-- Without ClassicAPI the list is hidden and Login uses DefaultServerLogin.

AUTOLOGIN_PAGE_SIZE = 4;

local accounts = {};
local selectedIndex = nil;
local currentPage = 0;
-- Set by "Change password": the password field stays open for a cached
-- account until another account is selected or the screen shows again.
local passwordForced = false;

local function HasCachedLogin()
	return C_Login ~= nil;
end

local function FindAccount(name)
	if ( not name or name == "" ) then
		return nil;
	end
	name = string.upper(name);
	for i = 1, table.getn(accounts) do
		if ( accounts[i] == name ) then
			return i;
		end
	end
	return nil;
end

local function LastPage()
	return math.max(0, math.floor((table.getn(accounts) - 1) / AUTOLOGIN_PAGE_SIZE));
end

local function UpdateList()
	local first = currentPage * AUTOLOGIN_PAGE_SIZE;
	for i = 1, AUTOLOGIN_PAGE_SIZE do
		local button = getglobal("AutologinAccountButton"..i);
		local name = accounts[first + i];
		button:UnlockHighlight();
		if ( name ) then
			local lastLogin = C_Login.GetLastLoginTime(name);
			getglobal("AutologinAccountButton"..i.."Name"):SetText(name);
			if ( lastLogin ) then
				getglobal("AutologinAccountButton"..i.."LastLogin"):SetText(
					"Last logged in: "..date("%m/%d/%Y", lastLogin));
			else
				getglobal("AutologinAccountButton"..i.."LastLogin"):SetText("");
			end
			button:Show();
			if ( selectedIndex == first + i ) then
				button:LockHighlight();
			end
		else
			button:Hide();
		end
	end
end

-- The password field shows unless the account name is a cached account. When
-- it hides, the Login button moves up into its place.
local function UpdatePasswordField()
	if ( passwordForced or not FindAccount(AccountLoginAccountEdit:GetText()) ) then
		AccountLoginPasswordEdit:Show();
		AccountLoginLoginButton:ClearAllPoints();
		AccountLoginLoginButton:SetPoint("TOP", 11, -519);
		AutologinChangePasswordButton:Hide();
	else
		AccountLoginPasswordEdit:SetText("");
		AccountLoginPasswordEdit:Hide();
		AccountLoginLoginButton:ClearAllPoints();
		AccountLoginLoginButton:SetPoint("TOP", AccountLoginPasswordEdit, "TOP", 0, 0);
		AutologinChangePasswordButton:Show();
	end
end

local function LoadAccounts()
	accounts = C_Login.GetCachedCredentials();
	selectedIndex = FindAccount(AccountLoginAccountEdit:GetText());
	if ( selectedIndex ) then
		currentPage = math.floor((selectedIndex - 1) / AUTOLOGIN_PAGE_SIZE);
	else
		currentPage = math.min(currentPage, LastPage());
	end
	UpdateList();
	UpdatePasswordField();
end

-- OnTextChanged of the account name.
function Autologin_OnNameUpdate(name)
	if ( not HasCachedLogin() ) then
		return;
	end
	selectedIndex = FindAccount(name);
	if ( selectedIndex ) then
		currentPage = math.floor((selectedIndex - 1) / AUTOLOGIN_PAGE_SIZE);
	end
	UpdateList();
	UpdatePasswordField();
end

local function SelectAccount(id)
	local name = accounts[currentPage * AUTOLOGIN_PAGE_SIZE + id];
	if ( not name ) then
		return;
	end
	passwordForced = false;
	AccountLoginPasswordEdit:SetText("");
	AccountLoginAccountEdit:SetText(name);
	-- SetText runs OnTextChanged only when the text changes.
	Autologin_OnNameUpdate(name);
end

function AutologinAccountButton_OnClick()
	SelectAccount(this:GetID());
end

function AutologinAccountButton_OnDoubleClick()
	SelectAccount(this:GetID());
	AccountLogin_Login();
end

function Autologin_ChangePassword()
	passwordForced = true;
	UpdatePasswordField();
	AccountLogin_FocusPassword();
end

function Autologin_RemoveAccount()
	local name = selectedIndex and accounts[selectedIndex];
	if ( not name ) then
		return;
	end
	C_Login.DeleteCachedCredentials(name);
	if ( string.upper(GetSavedAccountName()) == name ) then
		SetSavedAccountName("");
	end
	passwordForced = false;
	AccountLoginPasswordEdit:SetText("");
	AccountLoginAccountEdit:SetText("");
	LoadAccounts();
	AccountLogin_FocusAccountName();
end

function Autologin_NextPage()
	if ( currentPage < LastPage() ) then
		currentPage = currentPage + 1;
		UpdateList();
	end
end

function Autologin_PrevPage()
	if ( currentPage > 0 ) then
		currentPage = currentPage - 1;
		UpdateList();
	end
end

local function Autologin_OnShow()
	passwordForced = false;
	AccountLoginPasswordEdit:SetText("");
	AccountLoginAccountEdit:SetText(GetSavedAccountName());
	if ( HasCachedLogin() ) then
		AutologinAccountsFrame:Show();
		LoadAccounts();
	else
		AutologinAccountsFrame:Hide();
	end
	if ( AccountLoginAccountEdit:GetText() == "" ) then
		AccountLogin_FocusAccountName();
	elseif ( AccountLoginPasswordEdit:IsVisible() ) then
		AccountLogin_FocusPassword();
	end
end

local function Autologin_Login()
	local name = AccountLoginAccountEdit:GetText();
	if ( not HasCachedLogin() ) then
		DefaultServerLogin(name, AccountLoginPasswordEdit:GetText());
		AccountLoginPasswordEdit:SetText("");
	elseif ( AccountLoginPasswordEdit:IsVisible() ) then
		C_Login.Login(name, AccountLoginPasswordEdit);
	else
		C_Login.CachedLogin(name);
	end

	if ( AccountLoginSaveAccountName:GetChecked() ) then
		SetSavedAccountName(name);
	else
		SetSavedAccountName("");
	end
end

FADE_IN_TIME = 2;
DEFAULT_TOOLTIP_COLOR = {0.8, 0.8, 0.8, 0.09, 0.09, 0.09};
MAX_PIN_LENGTH = 10;

function AccountLogin_OnLoad()
	this:SetSequence(0);
	this:SetCamera(0);

	this:RegisterEvent("SHOW_SERVER_ALERT");
	this:RegisterEvent("SHOW_SURVEY_NOTIFICATION");

	local versionType, buildType, version, internalVersion, date = GetBuildInfo();
	AccountLoginVersion:SetText(format(VERSION_TEMPLATE, versionType, version, internalVersion, buildType, date));

	-- Color edit box backdrops
	local backdropColor = DEFAULT_TOOLTIP_COLOR;
	AccountLoginAccountEdit:SetBackdropBorderColor(backdropColor[1], backdropColor[2], backdropColor[3]);
	AccountLoginAccountEdit:SetBackdropColor(backdropColor[4], backdropColor[5], backdropColor[6]);
	AccountLoginPasswordEdit:SetBackdropBorderColor(backdropColor[1], backdropColor[2], backdropColor[3]);
	AccountLoginPasswordEdit:SetBackdropColor(backdropColor[4], backdropColor[5], backdropColor[6]);
	VirtualKeypadText:SetBackdropBorderColor(backdropColor[1], backdropColor[2], backdropColor[3]);
	VirtualKeypadText:SetBackdropColor(backdropColor[4], backdropColor[5], backdropColor[6]);
end

function AccountLogin_OnShow()
	CurrentGlueMusic = "Sound\\Music\\GlueScreenMusic\\wow_main_theme.mp3";

	AcceptTOS();
	AcceptEULA();
	local serverName = GetServerName();
	if(serverName) then
		AccountLoginRealmName:SetText(serverName);
	else
		AccountLoginRealmName:Hide()
	end

	Autologin_OnShow();
end

function AccountLogin_FocusPassword()
	AccountLoginPasswordEdit:SetFocus();
end

function AccountLogin_FocusAccountName()
	AccountLoginAccountEdit:SetFocus();
end

function AccountLogin_OnChar()
end

function AccountLogin_OnKeyDown()
	if ( arg1 == "ESCAPE" ) then
		if ( ConnectionHelpFrame:IsVisible() ) then
			ConnectionHelpFrame:Hide();
			AccountLoginUI:Show();
		elseif ( SurveyNotificationFrame:IsVisible() ) then
			-- do nothing
		else
			AccountLogin_Exit();
		end
		
	elseif ( arg1 == "ENTER" ) then
		if ( not TOSAccepted() ) then
			return;
		elseif ( TOSFrame:IsVisible() or ConnectionHelpFrame:IsVisible() ) then
			return;
		elseif ( SurveyNotificationFrame:IsVisible() ) then
			AccountLogin_SurveyNotificationDone(1);
		end
		AccountLogin_Login();
	elseif ( arg1 == "PRINTSCREEN" ) then
		Screenshot();
	end
end

function AccountLogin_OnEvent(event)
	if ( event == "SHOW_SERVER_ALERT" ) then
		ServerAlertText:SetText(arg1);
		ServerAlertScrollFrame:UpdateScrollChildRect();
		ServerAlertFrame:Show();
	elseif ( event == "SHOW_SURVEY_NOTIFICATION" ) then
		AccountLogin_ShowSurveyNotification();
	end
end

function AccountLogin_Login()
	PlaySound("gsLogin");
	Autologin_Login();
end

function AccountLogin_Turtle_Armory_Website()
	PlaySound("gsLoginNewAccount");
	LaunchURL(TURTLE_ARMORY_WEBSITE);
end

function AccountLogin_Turtle_Website()
	PlaySound("gsLoginNewAccount");
	LaunchURL(AUTH_TURTLE_WEBSITE);
end

function AccountLogin_Turtle_Knowledge_Database()
	PlaySound("gsLoginNewAccount");
	LaunchURL(TURTLE_KNOWLEDGE_DATABASE_WEBSITE);
end

function AccountLogin_Turtle_Community_Forum()
	PlaySound("gsLoginNewAccount");
	LaunchURL(TURTLE_COMMUNITY_FORUM_WEBSITE);
end

function AccountLogin_Turtle_Discord()
	PlaySound("gsLoginNewAccount");
	LaunchURL(TURTLE_DISCORD_WEBSITE);
end

function AccountLogin_Turtle_Reddit()
	PlaySound("gsLoginNewAccount");
	LaunchURL(TURTLE_REDDIT_WEBSITE);
end

function AccountLogin_Credits()
	if ( not GlueDialog:IsVisible() ) then
		PlaySound("gsTitleCredits");
		SetGlueScreen("credits");
	end
end

function AccountLogin_Cinematics()
	if ( not GlueDialog:IsVisible() ) then
		PlaySound("gsTitleIntroMovie");
		SetGlueScreen("movie");
	end
end

function AccountLogin_Options()
	PlaySound("gsTitleOptions");
end

function AccountLogin_Exit()
	PlaySound("gsTitleQuit");
	QuitGame();
end

function AccountLogin_ShowSurveyNotification()
	GlueDialog:Hide();
	AccountLoginUI:Hide();
	SurveyNotificationAccept:Enable();
	SurveyNotificationDecline:Enable();
	SurveyNotificationFrame:Show();
end

function AccountLogin_SurveyNotificationDone(accepted)
	SurveyNotificationFrame:Hide();
	SurveyNotificationAccept:Disable();
	SurveyNotificationDecline:Disable();
	SurveyNotificationDone(accepted);
	AccountLoginUI:Show();
end

-- Virtual keypad functions
local buttonText = {}
function VirtualKeypadFrame_OnEvent(event)
	if ( event == "PLAYER_ENTER_PIN" ) then
		for i=1, 10 do
			buttonText[i] = _G["arg"..i]
		end
	end
	-- Randomize location to prevent hacking (yeah right)
	local xPadding = 5;
	local yPadding = 10;
	local xPos = random(xPadding, GlueParent:GetWidth()-VirtualKeypadFrame:GetWidth()-xPadding);
	local yPos = random(yPadding, GlueParent:GetHeight()-VirtualKeypadFrame:GetHeight()-yPadding);
	--VirtualKeypadFrame:SetPoint("TOPLEFT", GlueParent, "TOPLEFT", xPos, -yPos);
	
	VirtualKeypadFrame:Show();
	VirtualKeypad_UpdateButtons();
end

function VirtualKeypadButton_OnClick()
	local text = VirtualKeypadText:GetText();
	if ( not text ) then
		text = "";
	end
	VirtualKeypadFrame.PIN = VirtualKeypadFrame.PIN..this:GetID();
	VirtualKeypadText:SetText(VirtualKeypadFrame.PIN);
	VirtualKeypad_UpdateButtons();
end

function VirtualKeypadOkayButton_OnClick()
	local PIN = VirtualKeypadText:GetText();
	local numNumbers = strlen(PIN);
	if numNumbers < 6 then return end
	local pinNumber = {};
	for i=1, MAX_PIN_LENGTH do
		if ( i <= numNumbers ) then
			pinNumber[i] = nil;
			for j=1, 10 do
				if tonumber(buttonText[j]) == tonumber(strsub(PIN,i,i)) then
					pinNumber[i] = j-1;
				end
			end
		else
			pinNumber[i] = nil;
		end
	end
	PINEntered(pinNumber[1], pinNumber[2], pinNumber[3], pinNumber[4], pinNumber[5], pinNumber[6], pinNumber[7], pinNumber[8], pinNumber[9], pinNumber[10]);
	VirtualKeypadFrame:Hide();
end

function VirtualKeypad_UpdateButtons()
end
