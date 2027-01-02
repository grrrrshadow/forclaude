/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/**
 * @file walker_robot.h The robot photographer of the walker (walker_robot.cpp).
 */

#ifndef WALKER_ROBOT_H
#define WALKER_ROBOT_H

#include "network/network_type.h"
#include "tile_type.h"

#include <optional>
#include <string>
#include <vector>

struct NetworkWalkerState;
struct ThreeDWitchLight;
struct ThreeDBlast;

bool WalkerRobotOut();
void WalkerRobotTakeOut(bool out);
void WalkerRobotStep(const NetworkWalkerState &me, double dt, bool riding);
void WalkerRobotGone();
void WalkerRobotForNetwork(NetworkWalkerState &st);
void WalkerRobotPoll();
std::optional<ClientID> WalkerRobotNear(double x, double y);
void ShowWalkerRobotView(ClientID owner);
bool WalkerRobotViewOpen();

/* For the view from the eyes (viewport.cpp). */
void AddWalkerRobotsToEye();
void AddWalkerRobotLights(std::vector<ThreeDWitchLight> &out);
void AddWalkerRobotGlows(std::vector<ThreeDBlast> &out);
bool WalkerRobotViewDrawing();
void AddWalkerRobotViewOwnWalker(float scale);

/* The rig. */
std::string DescribeWalkerRobot();
bool WalkerRobotRigPhoto(std::string &path);
bool WalkerRobotRigVideo(bool start, std::string &path);
std::string WalkerRobotRigClickPhoto();
std::optional<std::string> ToggleCinemaFilm(TileIndex origin);
const uint32_t *CinemaFilmFrame(TileIndex origin, int &w, int &h);
bool CinemaFilmPlaying();
std::string RigReadGif(const std::string &path);

#endif /* WALKER_ROBOT_H */
