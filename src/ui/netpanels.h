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
 * 2.4 (lane p): uploading a photo or a 360° panorama, and the viewer of one (ui/photoviewer.h).
 * (the port's) The browser's prompt() of the admin panel is a field in the panel itself (the port
 * has no prompt); the file to upload is chosen with a button (plat::pickFiles); a failure of the
 * viewer is a line in the HUD (the original's alert()).
 */
#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace fs::net {

class Online;
struct ServerImage;

void showAccount(Online& on, std::function<void()> back);
void showAdmin(Online& on, std::function<void()> back);
void showTogether(Online& on, std::function<void()> back, std::function<void()> openAccount);
/** 2.4 (lane p): uploading a picture (from the account panel) */
void showUpload(Online& on, std::function<void()> back);
/** 2.4 (lane p): a picture of the server in its viewer (over the game); `back`: what was there before */
void showImage(Online& on, const ServerImage& img, std::function<void()> back);

/** The address of the game with the server (and a token or a session to join) in it – for a link to share. */
std::string gameLink(const std::string& base, const std::string& server, const std::vector<std::pair<std::string, std::string>>& extra);

}  // namespace fs::net
