#pragma once


#include <string>
#include <unordered_map>

inline const std::unordered_map<std::string, std::string>& gs1EventFlagMap()
{
	static const std::unordered_map<std::string, std::string> m = {
		{"created", "onCreated"}, {"playerenters", "onPlayerEnters"}, {"playerleaves", "onPlayerLeaves"}, {"timeout", "onTimeout"},
		{"playertouchsme", "onPlayerTouchsMe"}, {"playerchats", "onPlayerChats"}, {"weaponfired", "onWeaponFired"},
		{"playerdies", "onPlayerDies"}, {"playerhurt", "onPlayerHurt"}, {"keypressed", "onKeyPressed"}, {"wasshot", "onWasShot"},
		{"washit", "onWasHit"}, {"actionleftmouse", "onActionLeftMouse"}, {"actionrightmouse", "onActionRightMouse"},
		{"actiondoublemouse", "onActionDoubleMouse"}, {"playerlogin", "onPlayerLogin"}, {"playerlogout", "onPlayerLogout"}};
	return m;
}
