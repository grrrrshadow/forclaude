/*
 * This file is part of ottd Decouple by Karel Mácha, a game built on OpenTTD.
 * Copyright (C) 2026 Karel Mácha. All rights not granted by the licence below are reserved.
 * This file is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2 only.
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with it. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 * The licence grants no right to the name "ottd Decouple" or its logo.
 */

/** @file walker_robot_widget.h Types related to the view of the robot photographer (walker_robot.cpp). */

#ifndef WIDGETS_WALKER_ROBOT_WIDGET_H
#define WIDGETS_WALKER_ROBOT_WIDGET_H

/** Widgets of the #WalkerRobotViewWindow class. */
enum WalkerRobotViewWidgets : WidgetID {
	WID_WRV_CAPTION, ///< Caption of the window: whose robot it is.
	WID_WRV_CANVAS,  ///< The robot's view.
	WID_WRV_PHOTO,   ///< Take a photo: to everyone logged in to the robot.
	WID_WRV_VIDEO,   ///< Record a video, or stop it: only for the one recording.
	WID_WRV_STATUS,  ///< What was saved, how long it records.
};

#endif /* WIDGETS_WALKER_ROBOT_WIDGET_H */
