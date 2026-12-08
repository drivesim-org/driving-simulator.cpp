// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/netpanels.ts @ v1.7.7
/**
 * The panels of the server (net/online.h): "Account / server" in the
 * settings – the server's address, signing in with a token or making an
 * account, the name, the tokens, the progress kept in step, signing out –,
 * the admin's panel for an admin account (all the server's admin API
 * offers), "Play together" in the pause menu – hosting a session, joining
 * one by code, link or list, the players, the chat, leaving.
 *
 * Each panel draws itself anew when something changes while it is open
 * (Online::redraw).  Plain DOM in the look of the other panels.
 *
 * (the port's) Uploading a photo or a 360° panorama and the viewer of one come with the reality
 * view's picture viewer (net/online.h); the browser's prompt() of the admin panel is a field in
 * the panel itself (the port has no prompt).
 */
#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace fs::net {

class Online;

void showAccount(Online& on, std::function<void()> back);
void showAdmin(Online& on, std::function<void()> back);
void showTogether(Online& on, std::function<void()> back, std::function<void()> openAccount);

/** The address of the game with the server (and a token or a session to join) in it – for a link to share. */
std::string gameLink(const std::string& base, const std::string& server, const std::vector<std::pair<std::string, std::string>>& extra);

}  // namespace fs::net
