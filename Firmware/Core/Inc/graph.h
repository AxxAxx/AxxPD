// Copyright 2026 Axel Johansson
// SPDX-License-Identifier: GPL-3.0-only
//
// This file is part of AxxPD. See LICENSE for details.

/**
 * @file    graph.h
 * @brief   Live V/I plot for the GRAPH UI screen.
 *
 * Maintains four 241-sample rolling buffers (one sample per pixel column) of
 * (voltage, current) pairs, one per time window, so the trace scrolls in 1 px
 * steps and another window can be shown at once with its own history:
 *   0=5s window (21ms/sample), 1=10s (42ms), 2=30s (125ms), 3=60s (250ms).
 * Renders a single grid with two Y-axes (V on the left, I on the right).
 * The V axis snaps to a nice maximum derived from the negotiated source
 * voltage; the I axis max is derived from the negotiated current.
 *
 * Sampling runs continuously regardless of which UI screen is active, so
 * history stays continuous when the user navigates away and back. Drawing
 * is gated by Graph_Draw() which is only called while the GRAPH screen is
 * the active screen.
 */
#ifndef __GRAPH_H
#define __GRAPH_H

#include <stdint.h>

/** Zero buffers and mark the grid as dirty. Call once from UI_Init(). */
void Graph_Init(void);

/** Record (V, I). Call on every main loop pass, whatever screen is active; each
 *  window takes a sample when its interval has passed. Returns 1 when the
 *  window on screen got one and its axes are drawn: call Graph_Draw() then. */
uint8_t Graph_Tick(uint32_t now, float voltage_v, float current_a);

/** Choose the window to show (0..3 = 5/10/30/60 s). Cheap when unchanged. */
void Graph_SetWindow(uint8_t w);

/** Draw or refresh the plot region. Call from the GRAPH screen draw path
 *  on each UI tick. */
void Graph_Draw(void);

/** Force the next Graph_Draw() to do a full plot redraw (grid + axes +
 *  history). Call when transitioning onto the GRAPH screen, since the UI
 *  performs a full LCD clear at screen transitions. */
void Graph_InvalidateGrid(void);

/** Autoscale-current override for the I axis (Display > Autoscale I).
 *  max_ma != 0 pins the I-axis ceiling to that value (typically 2x the load
 *  current sampled 1 s after output-on); 0 reverts to the negotiated charger
 *  maximum. Survives Graph_Init(); the
 *  main loop owns the sample/clear timing. */
void Graph_SetAutoscaleIMax(uint16_t max_ma);

#endif /* __GRAPH_H */
