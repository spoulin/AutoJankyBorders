#include "border.h"
#include "hashtable.h"
#include "misc/extern.h"
#include "windows.h"
#include "auto_color.h"
#include <pthread.h>
#include <time.h>

extern struct settings g_settings;
extern struct table g_windows;

static uint8_t color_channel(uint32_t color, int shift) {
  return (color >> shift) & 0xff;
}

static uint8_t interpolate_channel(uint8_t from, uint8_t to, double progress) {
  return (uint8_t)((double)from + ((double)to - (double)from) * progress + 0.5);
}

static uint32_t interpolate_color(uint32_t from, uint32_t to, double progress) {
  return ((uint32_t)interpolate_channel(color_channel(from, 24), color_channel(to, 24), progress) << 24)
       | ((uint32_t)interpolate_channel(color_channel(from, 16), color_channel(to, 16), progress) << 16)
       | ((uint32_t)interpolate_channel(color_channel(from, 8), color_channel(to, 8), progress) << 8)
       |  (uint32_t)interpolate_channel(color_channel(from, 0), color_channel(to, 0), progress);
}

static uint8_t color_difference(uint32_t first, uint32_t second) {
  uint8_t maximum = 0;
  for (int shift = 0; shift <= 16; shift += 8) {
    int difference = abs((int)color_channel(first, shift)
                         - (int)color_channel(second, shift));
    if (difference > maximum) maximum = difference;
  }
  return maximum;
}

static uint8_t gradient_difference(struct auto_colors first,
                                   struct auto_colors second) {
  uint8_t maximum = color_difference(first.top_left, second.top_left);
  uint8_t difference = color_difference(first.top_right, second.top_right);
  if (difference > maximum) maximum = difference;
  difference = color_difference(first.bottom_left, second.bottom_left);
  if (difference > maximum) maximum = difference;
  difference = color_difference(first.bottom_right, second.bottom_right);
  if (difference > maximum) maximum = difference;
  return maximum;
}

static struct auto_colors interpolate_colors(struct auto_colors from,
                                             struct auto_colors to,
                                             double progress) {
  return (struct auto_colors) {
    .top_left = interpolate_color(from.top_left, to.top_left, progress),
    .top_right = interpolate_color(from.top_right, to.top_right, progress),
    .bottom_left = interpolate_color(from.bottom_left, to.bottom_left, progress),
    .bottom_right = interpolate_color(from.bottom_right, to.bottom_right, progress)
  };
}

static void border_schedule_color_transition(uint32_t wid,
                                             uint64_t generation) {
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 16 * NSEC_PER_MSEC),
                 dispatch_get_main_queue(), ^{
    uint32_t lookup_wid = wid;
    struct border* border = table_find(&g_windows, &lookup_wid);
    if (!border || border->color_transition_generation != generation) return;

    double elapsed = CFAbsoluteTimeGetCurrent() - border->color_transition_started;
    double progress = elapsed / border->color_transition_duration;
    if (progress > 1.0) progress = 1.0;
    // Smoothstep avoids a visible jolt at the beginning and end of the morph.
    double eased_progress = progress * progress * (3.0 - 2.0 * progress);
    struct settings* settings = border_get_settings(border);
    if (settings->auto_gradient) {
      border->sampled_colors = interpolate_colors(border->transition_start_colors,
                                                   border->transition_target_colors,
                                                   eased_progress);
    } else {
      border->sampled_color = interpolate_color(border->transition_start_color,
                                                border->transition_target_color,
                                                eased_progress);
    }
    border->needs_redraw = true;
    border_update(border, false);

    if (progress < 1.0) {
      border_schedule_color_transition(wid, generation);
    }
  });
}

static void border_transition_to_color(struct border* border,
                                       struct settings* settings,
                                       uint32_t color) {
  if (!border->sampled_color_valid || settings->color_transition_ms == 0) {
    ++border->color_transition_generation;
    border->sampled_color = color;
    return;
  }
  if (color_difference(border->sampled_color, color)
      <= settings->color_threshold) return;

  border->transition_start_color = border->sampled_color;
  border->transition_target_color = color;
  border->color_transition_started = CFAbsoluteTimeGetCurrent();
  border->color_transition_duration = settings->color_transition_ms / 1000.0;
  uint64_t generation = ++border->color_transition_generation;
  border_schedule_color_transition(border->target_wid, generation);
}

static void border_transition_to_colors(struct border* border,
                                        struct settings* settings,
                                        struct auto_colors colors) {
  if (!border->sampled_color_valid || settings->color_transition_ms == 0) {
    ++border->color_transition_generation;
    border->sampled_colors = colors;
    return;
  }
  if (gradient_difference(border->sampled_colors, colors)
      <= settings->color_threshold) return;

  border->transition_start_colors = border->sampled_colors;
  border->transition_target_colors = colors;
  border->color_transition_started = CFAbsoluteTimeGetCurrent();
  border->color_transition_duration = settings->color_transition_ms / 1000.0;
  uint64_t generation = ++border->color_transition_generation;
  border_schedule_color_transition(border->target_wid, generation);
}

// Called after every capture. A color that stays the same doubles the delay
// before the next periodic sample, up to color_refresh_max; a color that
// changes brings it back to color_refresh. Each capture shows macOS's screen
// recording indicator, so a window whose content is stable is rarely sampled.
static void border_note_color_sample(struct border* border,
                                     struct settings* settings,
                                     bool changed) {
  double minimum = settings->color_refresh_ms / 1000.0;
  double maximum = settings->color_refresh_max_ms / 1000.0;
  if (changed || maximum <= minimum || border->color_refresh_interval <= 0.0) {
    border->color_refresh_interval = minimum;
  } else {
    border->color_refresh_interval *= 2.0;
    if (border->color_refresh_interval > maximum) {
      border->color_refresh_interval = maximum;
    }
  }
  border->last_color_refresh = CFAbsoluteTimeGetCurrent();
}

struct settings* border_get_settings(struct border* border) {
  assert(pthread_main_np() != 0);
  return border->setting_override.enabled
         ? &border->setting_override
         : &g_settings;
}

bool border_uses_auto_color(struct border* border) {
  return border_get_settings(border)->auto_color;
}

static void border_destroy_window(struct border* border) {
  if (border->context) CGContextRelease(border->context);
  if (border->wid) SLSReleaseWindow(border->cid, border->wid);
  border->wid = 0;
  border->context = NULL;
}

static bool border_check_too_small(struct border* border, CGRect window_frame) {
  CGRect smallest_rect = CGRectInset(window_frame, 1.0, 1.0);
  if (smallest_rect.size.width < 2.f * border->inner_radius
      || smallest_rect.size.height < 2.f * border->inner_radius) {
    return true;
  }
  return false;
}

static bool border_calculate_bounds(struct border* border, CGRect* frame, struct settings* settings) {
  CGRect window_frame;
  if (border->is_proxy) window_frame = border->target_bounds;
  else SLSGetWindowBounds(border->cid, border->target_wid, &window_frame);

  border->target_bounds = window_frame;
  border->too_small = border_check_too_small(border, window_frame);
  if (border->too_small) {
    border_hide(border);
    return false;
  }

  float border_offset = - settings->border_width - BORDER_PADDING;
  *frame = CGRectInset(window_frame, border_offset, border_offset);

  border->origin = frame->origin;
  frame->origin = CGPointZero;


  window_frame.origin = (CGPoint){ -border_offset, -border_offset };
  border->drawing_bounds = window_frame;

  return true;
}

static void border_draw(struct border* border, CGRect frame, struct settings* settings) {
  CGContextSaveGState(border->context);
  border->needs_redraw = false;
  struct color_style color_style = border->focused
                                   ? settings->active_window
                                   : settings->inactive_window;
  if (settings->auto_color) {
    if (!border->sampled_color_valid || border->needs_color_sample) {
      uint32_t sampled_color = 0;
      uint8_t alpha = settings->default_color >> 24;
      bool captured;
      bool changed;
      if (settings->auto_gradient) {
        struct auto_colors sampled_colors;
        captured = auto_color_sample_window_corners(border->target_wid,
                                                     alpha,
                                                     &sampled_colors);
        if (captured && settings->invert_auto_color) {
          sampled_colors.top_left = auto_color_invert(sampled_colors.top_left);
          sampled_colors.top_right = auto_color_invert(sampled_colors.top_right);
          sampled_colors.bottom_left = auto_color_invert(sampled_colors.bottom_left);
          sampled_colors.bottom_right = auto_color_invert(sampled_colors.bottom_right);
        }
        if (!captured) {
          sampled_colors = (struct auto_colors) {
            settings->default_color, settings->default_color,
            settings->default_color, settings->default_color
          };
        }
        changed = !border->sampled_color_valid
                  || gradient_difference(border->last_captured_colors,
                                         sampled_colors)
                     > settings->color_threshold;
        border->last_captured_colors = sampled_colors;
        border_transition_to_colors(border, settings, sampled_colors);
      } else {
        captured = auto_color_sample_window(border->target_wid,
                                            alpha,
                                            &sampled_color);
        if (captured && settings->invert_auto_color) {
          sampled_color = auto_color_invert(sampled_color);
        }
        if (!captured) sampled_color = settings->default_color;
        changed = !border->sampled_color_valid
                  || color_difference(border->last_captured_color,
                                      sampled_color)
                     > settings->color_threshold;
        border->last_captured_color = sampled_color;
        border_transition_to_color(border, settings, sampled_color);
      }
      // Cache the fallback too: a denied capture must not be retried for every
      // geometry update while a window is being resized.
      border_note_color_sample(border, settings, changed);
      border->sampled_color_valid = true;
      border->needs_color_sample = false;
    }
    if (!settings->auto_gradient) {
      color_style.stype = COLOR_STYLE_SOLID;
      color_style.color = border->sampled_color;
    }
  }

  CGGradientRef gradient = NULL;
  CGPoint gradient_dir[2];
  if (color_style.stype == COLOR_STYLE_SOLID
     || color_style.stype == COLOR_STYLE_GLOW) {
    bool glow = color_style.stype == COLOR_STYLE_GLOW;
    drawing_set_stroke_and_fill(border->context, color_style.color, glow);
  } else if (color_style.stype == COLOR_STYLE_GRADIENT) {
    CGAffineTransform trans = CGAffineTransformMakeScale(frame.size.width,
                                                         frame.size.height);
    gradient = drawing_create_gradient(&color_style.gradient,
                                       trans,
                                       gradient_dir          );
  }

  CGContextSetLineWidth(border->context, settings->border_width);
  CGContextClearRect(border->context, frame);

  CGRect path_rect = border->drawing_bounds;
  CGMutablePathRef inner_clip_path = CGPathCreateMutable();
  if (settings->border_style == BORDER_STYLE_SQUARE
      && settings->border_order == BORDER_ORDER_ABOVE
      && settings->border_width >= BORDER_TSMW) {
    // Inset the frame to overlap the rounding of macOS windows to create a
    // truly square border
    path_rect = CGRectInset(border->drawing_bounds,
                            BORDER_TSMN,
                            BORDER_TSMN            );

    CGPathAddRect(inner_clip_path, NULL, path_rect);
  } else {
    CGPathAddRoundedRect(inner_clip_path,
                         NULL,
                         CGRectInset(path_rect, 1.0, 1.0),
                         border->inner_radius,
                         border->inner_radius             );
  }
  drawing_clip_between_rect_and_path(border->context, frame, inner_clip_path);

  if (settings->auto_color && settings->auto_gradient) {
    CGImageRef image = auto_color_create_bilinear_gradient(border->sampled_colors);
    if (image) {
      CGContextSaveGState(border->context);
      if (settings->border_style == BORDER_STYLE_SQUARE) {
        drawing_add_rect_with_inset(border->context,
                                    path_rect,
                                    -settings->border_width / 2.f);
        CGContextClip(border->context);
      } else {
        float corner_radius = settings->border_style == BORDER_STYLE_ROUND_UNIFORM
                              ? 9.0 : border->radius;
        drawing_add_rounded_rect(border->context, path_rect, corner_radius);
        CGContextReplacePathWithStrokedPath(border->context);
        CGContextClip(border->context);
      }
      CGContextDrawImage(border->context, frame, image);
      CGContextRestoreGState(border->context);
      CGImageRelease(image);
    }
  } else if (settings->border_style == BORDER_STYLE_SQUARE) {
    if (color_style.stype == COLOR_STYLE_SOLID
       || color_style.stype == COLOR_STYLE_GLOW) {
      drawing_draw_square_with_inset(border->context,
                                     path_rect,
                                     -settings->border_width / 2.f);
    }
    else if (color_style.stype == COLOR_STYLE_GRADIENT) {
      drawing_draw_square_gradient_with_inset(border->context,
                                              gradient,
                                              gradient_dir,
                                              path_rect,
                                              -settings->border_width / 2.f);
    }
  } else {
    float corner_radius = settings->border_style == BORDER_STYLE_ROUND_UNIFORM ? 9.0 : border->radius;

    if (settings->border_style == BORDER_STYLE_ROUND_UNIFORM) {
      drawing_draw_rounded_rect_with_inset(border->context,
                                           path_rect,
                                           corner_radius,
                                           true            );
    }

    if (color_style.stype == COLOR_STYLE_SOLID
       || color_style.stype == COLOR_STYLE_GLOW) {
      drawing_draw_rounded_rect_with_inset(border->context,
                                           path_rect,
                                           corner_radius,
                                           false           );
    } else if (color_style.stype == COLOR_STYLE_GRADIENT) {
      drawing_draw_rounded_gradient_with_inset(border->context,
                                               gradient,
                                               gradient_dir,
                                               path_rect,
                                               corner_radius  );
    }
  }
  CGGradientRelease(gradient);

  if (settings->show_background && settings->border_order != 1) {
    CGContextRestoreGState(border->context);
    CGContextSaveGState(border->context);
    color_style = settings->background;
    if (color_style.stype == COLOR_STYLE_SOLID
       || color_style.stype == COLOR_STYLE_GLOW) {
      drawing_draw_filled_path(border->context,
                               inner_clip_path,
                               color_style.color);
    }
  }
  CFRelease(inner_clip_path);
  CGContextFlush(border->context);
  CGContextRestoreGState(border->context);
  SLSFlushWindowContentRegion(border->cid, border->wid, NULL);
  SLSWindowThaw(border->cid, border->wid);
}

void border_create_window(struct border* border, CGRect frame, bool unmanaged, bool hidpi) {
  pthread_mutex_lock(&border->mutex);
  int cid = border->cid;
  border->wid = window_create(cid, frame, hidpi, unmanaged);

  border->frame = frame;
  border->needs_redraw = true;
  border->context = SLWindowContextCreate(cid, border->wid, NULL);
  CGContextSetInterpolationQuality(border->context, kCGInterpolationNone);

  if (!border->sid) border->sid = window_space_id(cid, border->target_wid);
  window_send_to_space(cid, border->wid, border->sid);
  pthread_mutex_unlock(&border->mutex);
}

void border_update_internal(struct border* border, struct settings* settings) {
  if (border->external_proxy_wid) return;

  int cid = border->cid;
  CGRect frame;
  if (!border_calculate_bounds(border, &frame, settings)) return;

  uint64_t tags = window_tags(cid, border->target_wid);
  border->sticky = tags & WINDOW_TAG_STICKY;
  if (!border->sticky && !is_space_visible(cid, border->sid)) return;


  bool shown = false;
  SLSWindowIsOrderedIn(cid, border->target_wid, &shown);
  // A title change of a hidden app's window (a radio stream in VLC) must not
  // bring its border back.
  if (shown && !window_on_screen(border->target_wid)) shown = false;
  if (!shown && !border->is_proxy) {
    border_hide(border);
    return;
  } 

  int level = window_level(cid, border->target_wid);
  int sub_level = window_sub_level(cid, border->target_wid);

  if (!border->wid) {
    border_create_window(border,
                         frame,
                         border->is_proxy,
                         settings->hidpi  );
  }

  bool disabled_update = false;
  if (!CGRectEqualToRect(frame, border->frame)) {
    disabled_update = true;
    SLSDisableUpdate(cid);

    CFTypeRef frame_region;
    CGSNewRegionWithRect(&frame, &frame_region);

    SLSWindowFreezeWithOptions(border->cid, border->wid, NULL);
    SLSSetWindowShape(border->cid, border->wid, border->origin.x, border->origin.y, frame_region);
    CFRelease(frame_region);

    border->needs_redraw = true;
    border->frame = frame;
  }

  if (border->needs_redraw) border_draw(border, frame, settings);

  CFTypeRef transaction = SLSTransactionCreate(cid);
  if(!transaction) return;
  SLSTransactionMoveWindowWithGroup(transaction, border->wid, border->origin);

  if (!border->is_proxy) {
    CGAffineTransform transform = CGAffineTransformIdentity;
    transform.tx = -border->origin.x;
    transform.ty = -border->origin.y;
    SLSTransactionSetWindowTransform(transaction,
                                     border->wid,
                                     0,
                                     0,
                                     transform   );
  }
  SLSTransactionSetWindowLevel(transaction, border->wid, level);
  SLSTransactionSetWindowSubLevel(transaction, border->wid, sub_level);
  SLSTransactionOrderWindow(transaction,
                            border->wid,
                            settings->border_order,
                            border->target_wid      );
  SLSTransactionCommit(transaction, 0);
  CFRelease(transaction);

  uint64_t set_tags = (1ULL << 1) | (1ULL << 9);
  uint64_t clear_tags = 0;

  if (border->sticky) {
    set_tags |= WINDOW_TAG_STICKY;
    clear_tags |= (1ULL << 45);
  }

  SLSSetWindowTags(cid, border->wid, &set_tags, 0x40);
  SLSClearWindowTags(cid, border->wid, &clear_tags, 0x40);

  if (disabled_update) SLSReenableUpdate(cid);
}

static void* border_update_async_proc(void* context) {
  struct {
    struct border* border;
    struct settings settings;
  }* payload = context;

  pthread_mutex_lock(&payload->border->mutex);
  border_update_internal(payload->border, &payload->settings);
  pthread_mutex_unlock(&payload->border->mutex);
  free(payload);
  return NULL;
}

void border_init(struct border* border, int cid) {
  memset(border, 0, sizeof(struct border));
  pthread_mutexattr_t mattr;
  pthread_mutexattr_init(&mattr);
  pthread_mutexattr_settype(&mattr, PTHREAD_MUTEX_RECURSIVE);
  pthread_mutex_init(&border->mutex, &mattr);
  animation_init(&border->animation);
  if (cid) border->cid = cid;
  else border->cid = SLSMainConnectionID();
}

struct border* border_create() {
  struct border* border = malloc(sizeof(struct border));
  int cid = 0;
  SLSNewConnection(0, &cid);
  border_init(border, cid);
  return border;
}

void border_destroy(struct border* border) {
  border_hide(border);
  dispatch_async(dispatch_get_main_queue(), ^{
    pthread_mutex_lock(&border->mutex);
    border_destroy_window(border);
    if (border->proxy) border_destroy(border->proxy);
    animation_stop(&border->animation);
    if (!border->is_proxy && border->cid != SLSMainConnectionID())
      SLSReleaseConnection(border->cid);
    pthread_mutex_unlock(&border->mutex);
    free(border);
  });
}

void border_move(struct border* border) {
  pthread_mutex_lock(&border->mutex);
  if (border->external_proxy_wid) {
    pthread_mutex_unlock(&border->mutex);
    return;
  }
  pthread_mutex_unlock(&border->mutex);

  struct settings* settings = border_get_settings(border);
  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_HIGH, 0), ^{
    pthread_mutex_lock(&border->mutex);
    CGRect window_frame;
    SLSGetWindowBounds(border->cid, border->target_wid, &window_frame);
    CGPoint origin = { .x = window_frame.origin.x
                            - settings->border_width
                            - BORDER_PADDING,
                       .y = window_frame.origin.y
                            - settings->border_width
                            - BORDER_PADDING          };

    CFTypeRef transaction = SLSTransactionCreate(border->cid);
    if (transaction) {
      SLSTransactionMoveWindowWithGroup(transaction, border->wid, origin);
      SLSTransactionCommit(transaction, 0);
      CFRelease(transaction);
    }
    border->target_bounds = window_frame;
    border->origin = origin;
    pthread_mutex_unlock(&border->mutex);
  });
}

void border_update(struct border* border, bool try_async) {
  pthread_mutex_lock(&border->mutex);
  struct settings* settings = border_get_settings(border);
  border_update_internal(border, settings);
  pthread_mutex_unlock(&border->mutex);
  return;

  if (!border->wid || !try_async) {
    border_update_internal(border, settings);
    pthread_mutex_unlock(&border->mutex);
    return;
  }

  struct payload {
    struct border* border;
    struct settings settings;
  }* payload = malloc(sizeof(struct payload));

  payload->border = border;
  payload->settings = *settings;

  pthread_t thread;
  pthread_create(&thread, NULL, border_update_async_proc, payload);
  pthread_detach(thread);
  pthread_mutex_unlock(&border->mutex);
}

void border_hide(struct border* border) {
  pthread_mutex_lock(&border->mutex);
  if (border->wid) {
    CFTypeRef transaction = SLSTransactionCreate(border->cid);
    if (transaction) {
      SLSTransactionOrderWindow(transaction,
                                border->wid,
                                0,
                                border->target_wid);
      SLSTransactionCommit(transaction, 0);
      CFRelease(transaction);
    }
  }
  pthread_mutex_unlock(&border->mutex);
}

void border_unhide(struct border* border) {
  pthread_mutex_lock(&border->mutex);
  if (border->too_small
      || border->external_proxy_wid
      || (!border->sticky && !is_space_visible(border->cid, border->sid))) {
    pthread_mutex_unlock(&border->mutex);
    return;
  }

  if (border->wid) {
    struct settings* settings = border_get_settings(border);
    CFTypeRef transaction = SLSTransactionCreate(border->cid);
    if (transaction) {
      SLSTransactionOrderWindow(transaction,
                                border->wid,
                                settings->border_order,
                                border->target_wid      );
      SLSTransactionCommit(transaction, 0);
      CFRelease(transaction);
    }
  }
  pthread_mutex_unlock(&border->mutex);
}
