/* -*- mode: C; c-file-style: "gnu"; indent-tabs-mode: nil; -*-
 *
 * Copyright (C) 2019 Purism SPC
 * Copyright (C) 2017 Mohammed Sadiq <sadiq@sadiqpk.org>
 * Copyright (C) 2010 Red Hat, Inc
 * Copyright (C) 2008 William Jon McCann <jmccann@redhat.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "cc-about-page.h"
#include "cc-hostname-entry.h"
#include "cc-list-row.h"
#include "cc-system-details-window.h"
#include "eos-updater-generated.h"

#include <config.h>
#include <glib/gi18n.h>

typedef enum {
  EOS_UPDATER_STATE_NONE = 0,
  EOS_UPDATER_STATE_READY,
  EOS_UPDATER_STATE_ERROR,
  EOS_UPDATER_STATE_POLLING,
  EOS_UPDATER_STATE_UPDATE_AVAILABLE,
  EOS_UPDATER_STATE_FETCHING,
  EOS_UPDATER_STATE_UPDATE_READY,
  EOS_UPDATER_STATE_APPLYING_UPDATE,
  EOS_UPDATER_STATE_UPDATE_APPLIED,
  EOS_UPDATER_N_STATES,
} EosUpdaterState;

#define EOS_UPDATER_ERROR_LIVE_BOOT_STR "com.endlessm.Updater.Error.LiveBoot"
#define EOS_UPDATER_ERROR_NON_OSTREE_STR "com.endlessm.Updater.Error.NotOstreeSystem"

struct _CcAboutPage
{
  AdwNavigationPage parent_instance;

  AdwActionRow    *disk_row;
  AdwActionRow    *hardware_model_row;
  AdwActionRow    *memory_row;
  GtkPicture      *os_logo;
  AdwActionRow    *os_name_row;
  AdwActionRow    *processor_row;

  AdwDialog       *system_details_window;
  guint            create_system_details_id;

  /* EOS Updater */
  AdwActionRow    *os_updates_row;
  GtkSpinner      *os_updates_spinner;
  GtkProgressBar  *os_updates_progress;
  GtkButton       *os_updates_button;
  EosUpdater      *updater_proxy;
  GDBusProxy      *session_proxy;
  GCancellable    *updater_cancellable;
  gboolean         updater_activated;
};

G_DEFINE_TYPE (CcAboutPage, cc_about_page, ADW_TYPE_NAVIGATION_PAGE)

/* EOS Updater functions */

static gboolean
is_updater_state_spinning (CcAboutPage *self,
                           EosUpdaterState state)
{
  switch (state)
    {
    case EOS_UPDATER_STATE_POLLING:
    case EOS_UPDATER_STATE_FETCHING:
    case EOS_UPDATER_STATE_APPLYING_UPDATE:
      return TRUE;
    default:
      return FALSE;
    }
}

static gboolean
is_updater_state_interactive (CcAboutPage *self,
                              EosUpdaterState state)
{
  switch (state)
    {
    case EOS_UPDATER_STATE_READY:
      return TRUE;
    case EOS_UPDATER_STATE_ERROR:
    case EOS_UPDATER_STATE_UPDATE_AVAILABLE:
    case EOS_UPDATER_STATE_UPDATE_READY:
      return (!self->updater_activated);
    case EOS_UPDATER_STATE_UPDATE_APPLIED:
      return TRUE;
    default:
      return FALSE;
    }
}

static const gchar *
get_button_label_for_updater_state (CcAboutPage *self,
                                    EosUpdaterState state)
{
  switch (state)
    {
    case EOS_UPDATER_STATE_NONE:
    case EOS_UPDATER_STATE_READY:
      return _("Check Now");
    case EOS_UPDATER_STATE_ERROR:
      return _("Retry");
    case EOS_UPDATER_STATE_POLLING:
      return _("Checking…");
    case EOS_UPDATER_STATE_UPDATE_AVAILABLE:
    case EOS_UPDATER_STATE_UPDATE_READY:
      return _("Install");
    case EOS_UPDATER_STATE_FETCHING:
    case EOS_UPDATER_STATE_APPLYING_UPDATE:
      return _("Updating…");
    case EOS_UPDATER_STATE_UPDATE_APPLIED:
      return _("Restart");
    default:
      return _("Check Now");
    }
}

static const gchar *
get_subtitle_for_updater_state (CcAboutPage *self,
                                EosUpdaterState state)
{
  switch (state)
    {
    case EOS_UPDATER_STATE_NONE:
    case EOS_UPDATER_STATE_READY:
      if (self->updater_activated)
        return _("No updates available");
      else
        return "";
    case EOS_UPDATER_STATE_ERROR:
      return _("Update failed");
    case EOS_UPDATER_STATE_POLLING:
      return _("Checking for updates…");
    case EOS_UPDATER_STATE_UPDATE_AVAILABLE:
      return _("Update available");
    case EOS_UPDATER_STATE_UPDATE_READY:
      return _("Ready to install");
    case EOS_UPDATER_STATE_FETCHING:
      return _("Downloading update…");
    case EOS_UPDATER_STATE_APPLYING_UPDATE:
      return _("Installing update…");
    case EOS_UPDATER_STATE_UPDATE_APPLIED:
      return _("Update installed");
    default:
      return "";
    }
}

static void
updates_apply_completed (GObject *object,
                         GAsyncResult *res,
                         gpointer user_data);

static void
updates_fetch_completed (GObject *object,
                         GAsyncResult *res,
                         gpointer user_data);

static void
updates_poll_completed (GObject *object,
                        GAsyncResult *res,
                        gpointer user_data);

static void
sync_state_from_updater (CcAboutPage *self,
                         gboolean is_initial_state);

static void
updates_maybe_do_automatic_step (CcAboutPage *self)
{
  EosUpdaterState state;

  if (!self->updater_activated)
    return;

  state = eos_updater_get_state (self->updater_proxy);
  switch (state)
    {
    case EOS_UPDATER_STATE_UPDATE_AVAILABLE:
      eos_updater_call_fetch (self->updater_proxy,
                              self->updater_cancellable,
                              updates_fetch_completed, self);
      break;
    case EOS_UPDATER_STATE_UPDATE_READY:
      eos_updater_call_apply (self->updater_proxy,
                              self->updater_cancellable,
                              updates_apply_completed, self);
      break;
    default:
      break;
    }
}

static void
sync_state_from_updater (CcAboutPage *self,
                         gboolean is_initial_state)
{
  EosUpdaterState state;
  gboolean is_live_boot, is_non_ostree;
  gboolean state_spinning, state_interactive, state_fetching;
  const gchar *button_label, *subtitle, *error_name;

  state = eos_updater_get_state (self->updater_proxy);
  error_name = eos_updater_get_error_name (self->updater_proxy);
  is_live_boot = state == EOS_UPDATER_STATE_ERROR &&
    g_strcmp0 (error_name, EOS_UPDATER_ERROR_LIVE_BOOT_STR) == 0;
  is_non_ostree = state == EOS_UPDATER_STATE_ERROR &&
    g_strcmp0 (error_name, EOS_UPDATER_ERROR_NON_OSTREE_STR) == 0;

  /* Attempt to clear the error by pretending to be ready, which will
   * trigger a poll
   */
  if (state == EOS_UPDATER_STATE_ERROR && is_initial_state)
    state = EOS_UPDATER_STATE_READY;

  state_fetching = (state == EOS_UPDATER_STATE_FETCHING);
  state_spinning = is_updater_state_spinning (self, state) && !state_fetching;
  state_interactive = is_updater_state_interactive (self, state);
  button_label = get_button_label_for_updater_state (self, state);
  subtitle = get_subtitle_for_updater_state (self, state);

  gtk_widget_set_visible (GTK_WIDGET (self->os_updates_spinner), state_spinning);
  gtk_spinner_set_spinning (self->os_updates_spinner, state_spinning);

  gtk_widget_set_visible (GTK_WIDGET (self->os_updates_progress), state_fetching);
  if (!state_fetching)
    gtk_progress_bar_set_fraction (self->os_updates_progress, 0.0);

  gtk_widget_set_visible (GTK_WIDGET (self->os_updates_row), !is_live_boot && !is_non_ostree);
  gtk_widget_set_sensitive (GTK_WIDGET (self->os_updates_button), state_interactive);
  gtk_button_set_label (self->os_updates_button, button_label);
  adw_action_row_set_subtitle (self->os_updates_row, subtitle);

  /* Remove all CSS classes first */
  gtk_widget_remove_css_class (GTK_WIDGET (self->os_updates_button), "suggested-action");
  gtk_widget_remove_css_class (GTK_WIDGET (self->os_updates_button), "destructive-action");

  /* Apply style based on state */
  if (state == EOS_UPDATER_STATE_UPDATE_APPLIED)
    gtk_widget_add_css_class (GTK_WIDGET (self->os_updates_button), "destructive-action");
  else if (state == EOS_UPDATER_STATE_UPDATE_AVAILABLE || state == EOS_UPDATER_STATE_UPDATE_READY)
    gtk_widget_add_css_class (GTK_WIDGET (self->os_updates_button), "suggested-action");

  updates_maybe_do_automatic_step (self);
}

static void
updater_state_changed (EosUpdater *proxy,
                       GParamSpec *pspec,
                       CcAboutPage *self)
{
  sync_state_from_updater (self, FALSE);
}

static void
updater_progress_changed (EosUpdater *proxy,
                          gint64 fetched,
                          gint64 expected,
                          CcAboutPage *self)
{
  gdouble fraction;

  if (expected > 0)
    fraction = (gdouble) fetched / (gdouble) expected;
  else
    fraction = 0.0;

  gtk_progress_bar_set_fraction (self->os_updates_progress, fraction);
}

static void
sync_initial_state_from_updater (CcAboutPage *self)
{
  self->updater_cancellable = g_cancellable_new ();
  sync_state_from_updater (self, TRUE);
  g_signal_connect (self->updater_proxy, "notify::state",
                    G_CALLBACK (updater_state_changed), self);
  g_signal_connect (self->updater_proxy, "progress",
                    G_CALLBACK (updater_progress_changed), self);
}

static void
updates_apply_completed (GObject *object,
                         GAsyncResult *res,
                         gpointer user_data)
{
  EosUpdater *proxy = (EosUpdater *) object;
  GError *error = NULL;

  eos_updater_call_apply_finish (proxy, res, &error);
  if (error != NULL)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          CcAboutPage *self = user_data;
          g_warning ("Failed to call Apply() on EOS updater: %s", error->message);
          sync_state_from_updater (self, FALSE);
        }

      g_error_free (error);
    }
}

static void
updates_fetch_completed (GObject *object,
                         GAsyncResult *res,
                         gpointer user_data)
{
  EosUpdater *proxy = (EosUpdater *) object;
  GError *error = NULL;

  eos_updater_call_fetch_finish (proxy, res, &error);
  if (error != NULL)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          CcAboutPage *self = user_data;
          g_warning ("Failed to call Fetch() on EOS updater: %s", error->message);
          sync_state_from_updater (self, FALSE);
        }

      g_error_free (error);
    }
}

static void
updates_poll_completed (GObject *object,
                        GAsyncResult *res,
                        gpointer user_data)
{
  EosUpdater *proxy = (EosUpdater *) object;
  GError *error = NULL;

  eos_updater_call_poll_finish (proxy, res, &error);
  if (error != NULL)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        {
          CcAboutPage *self = user_data;
          g_warning ("Failed to call Poll() on EOS updater: %s", error->message);
          sync_state_from_updater (self, FALSE);
        }

      g_error_free (error);
    }
}

static void
on_updates_button_clicked_cb (CcAboutPage *self)
{
  EosUpdaterState state;

  state = eos_updater_get_state (self->updater_proxy);
  g_assert (is_updater_state_interactive (self, state));
  self->updater_activated = TRUE;

  switch (state)
    {
    case EOS_UPDATER_STATE_ERROR:
    case EOS_UPDATER_STATE_READY:
      eos_updater_call_poll (self->updater_proxy,
                             self->updater_cancellable,
                             updates_poll_completed, self);
      break;
    case EOS_UPDATER_STATE_UPDATE_AVAILABLE:
      eos_updater_call_fetch (self->updater_proxy,
                              self->updater_cancellable,
                              updates_fetch_completed, self);
      break;
    case EOS_UPDATER_STATE_UPDATE_READY:
      eos_updater_call_apply (self->updater_proxy,
                              self->updater_cancellable,
                              updates_apply_completed, self);
      break;
    case EOS_UPDATER_STATE_UPDATE_APPLIED:
      g_dbus_proxy_call (self->session_proxy,
                         "Reboot",
                         NULL,
                         G_DBUS_CALL_FLAGS_NONE,
                         -1, NULL, NULL, NULL);
      break;
    default:
      g_assert_not_reached ();
    }
}

/* End of EOS Updater functions */

static void
about_page_setup_overview (CcAboutPage *self)
{
  guint64 ram_size;
  g_autofree char *memory_text = NULL;
  g_autofree char *cpu_text = NULL;
  g_autofree char *os_name_text = NULL;
  g_autofree char *hardware_model_text = NULL;
  g_autofree gchar *disk_capacity_string = NULL;

  hardware_model_text = get_hardware_model_string ();
  adw_action_row_set_subtitle (self->hardware_model_row, hardware_model_text);
  gtk_widget_set_visible (GTK_WIDGET (self->hardware_model_row), hardware_model_text != NULL);

  ram_size = get_ram_size_dmi ();
  if (ram_size == 0)
    ram_size = get_ram_size_libgtop ();
  memory_text = g_format_size_full (ram_size, G_FORMAT_SIZE_IEC_UNITS);
  adw_action_row_set_subtitle (self->memory_row, memory_text);

  cpu_text = get_cpu_info ();
  adw_action_row_set_subtitle (self->processor_row, cpu_text);

  disk_capacity_string = get_primary_disk_info ();
  if (disk_capacity_string == NULL)
    disk_capacity_string = g_strdup (_("Unknown"));
  adw_action_row_set_subtitle (self->disk_row, disk_capacity_string);

  os_name_text = get_os_name ();
  adw_action_row_set_subtitle (self->os_name_row, os_name_text);
}

static gboolean
cc_about_page_create_system_details (CcAboutPage *self)
{
  if (!self->system_details_window)
    {
      self->system_details_window = ADW_DIALOG (cc_system_details_window_new ());
      g_object_ref_sink (self->system_details_window);
    }

  g_clear_handle_id (&self->create_system_details_id, g_source_remove);

  return G_SOURCE_REMOVE;
}

static void
cc_about_page_open_system_details (CcAboutPage *self)
{
  cc_about_page_create_system_details (self);

  adw_dialog_present (self->system_details_window, GTK_WIDGET (self));
}

#if !defined(DISTRIBUTOR_LOGO) || defined(DARK_MODE_DISTRIBUTOR_LOGO)
static gboolean
use_dark_theme (CcAboutPage *self)
{
  AdwStyleManager *style_manager = adw_style_manager_get_default ();

  return adw_style_manager_get_dark (style_manager);
}
#endif

static void
setup_os_logo (CcAboutPage *self)
{
#ifdef DISTRIBUTOR_LOGO
#ifdef DARK_MODE_DISTRIBUTOR_LOGO
  if (use_dark_theme (self))
    {
      gtk_picture_set_filename (self->os_logo, DARK_MODE_DISTRIBUTOR_LOGO);
      return;
    }
#endif
  gtk_picture_set_filename (self->os_logo, DISTRIBUTOR_LOGO);
  return;
#else
  GtkIconTheme *icon_theme;
  g_autofree char *logo_name = g_get_os_info ("LOGO");
  g_autoptr(GtkIconPaintable) icon_paintable = NULL;
  g_autoptr(GPtrArray) array = NULL;
  g_autoptr(GIcon) icon = NULL;
  gboolean dark;

  dark = use_dark_theme (self);
  if (logo_name == NULL)
    logo_name = g_strdup ("gnome-logo");

  array = g_ptr_array_new_with_free_func (g_free);
  if (dark)
    g_ptr_array_add (array, (gpointer) g_strdup_printf ("%s-text-dark", logo_name));
  g_ptr_array_add (array, (gpointer) g_strdup_printf ("%s-text", logo_name));
  if (dark)
    g_ptr_array_add (array, (gpointer) g_strdup_printf ("%s-dark", logo_name));
  g_ptr_array_add (array, (gpointer) g_strdup_printf ("%s", logo_name));

  icon = g_themed_icon_new_from_names ((char **) array->pdata, array->len);
  icon_theme = gtk_icon_theme_get_for_display (gdk_display_get_default ());
  icon_paintable = gtk_icon_theme_lookup_by_gicon (icon_theme, icon,
                                                   192,
                                                   gtk_widget_get_scale_factor (GTK_WIDGET (self)),
                                                   gtk_widget_get_direction (GTK_WIDGET (self)),
                                                   0);
  gtk_picture_set_paintable (self->os_logo, GDK_PAINTABLE (icon_paintable));
#endif
}

static void
on_donate_button_clicked_cb (CcAboutPage *self)
{
  g_app_info_launch_default_for_uri ("https://donate.gnome.org/", NULL, NULL);
}

static void
cc_about_page_dispose (GObject *object)
{
  CcAboutPage *self = CC_ABOUT_PAGE (object);

  if (self->system_details_window)
    adw_dialog_force_close (self->system_details_window);
  g_clear_object (&self->system_details_window);

  g_clear_handle_id (&self->create_system_details_id, g_source_remove);

  if (self->updater_cancellable)
    {
      g_cancellable_cancel (self->updater_cancellable);
      g_clear_object (&self->updater_cancellable);
    }

  g_clear_object (&self->updater_proxy);
  g_clear_object (&self->session_proxy);

  G_OBJECT_CLASS (cc_about_page_parent_class)->dispose (object);
}

static void
cc_about_page_class_init (CcAboutPageClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  object_class->dispose = cc_about_page_dispose;

  g_type_ensure (CC_TYPE_HOSTNAME_ENTRY);

  gtk_widget_class_set_template_from_resource (widget_class, "/org/gnome/control-center/system/about/cc-about-page.ui");

  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, disk_row);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, hardware_model_row);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, memory_row);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, os_logo);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, os_name_row);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, processor_row);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, os_updates_row);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, os_updates_spinner);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, os_updates_progress);
  gtk_widget_class_bind_template_child (widget_class, CcAboutPage, os_updates_button);

  gtk_widget_class_bind_template_callback (widget_class, cc_about_page_open_system_details);
  gtk_widget_class_bind_template_callback (widget_class, on_donate_button_clicked_cb);
  gtk_widget_class_bind_template_callback (widget_class, on_updates_button_clicked_cb);
}

static void
cc_about_page_init (CcAboutPage *self)
{
  AdwStyleManager *style_manager;
  g_autoptr(GError) error = NULL;

  gtk_widget_init_template (GTK_WIDGET (self));

  about_page_setup_overview (self);

  style_manager = adw_style_manager_get_default ();
  g_signal_connect_object (style_manager, "notify::dark", G_CALLBACK (setup_os_logo), self, G_CONNECT_SWAPPED);
  setup_os_logo (self);

  /* Initialize EOS updater */
  self->updater_proxy = eos_updater_proxy_new_for_bus_sync (G_BUS_TYPE_SYSTEM,
                                                             G_DBUS_PROXY_FLAGS_NONE,
                                                             "com.endlessm.Updater",
                                                             "/com/endlessm/Updater",
                                                             NULL,
                                                             &error);

  if (error != NULL)
    {
      g_critical ("Unable to get a proxy to the EOS updater: %s. Updates will not be available.",
                  error->message);
      g_clear_error (&error);
    }

  self->session_proxy = g_dbus_proxy_new_for_bus_sync (G_BUS_TYPE_SESSION,
                                                        G_DBUS_PROXY_FLAGS_NONE,
                                                        NULL,
                                                        "org.gnome.SessionManager",
                                                        "/org/gnome/SessionManager",
                                                        "org.gnome.SessionManager",
                                                        NULL,
                                                        &error);

  if (error != NULL)
    {
      g_critical ("Unable to get a proxy to gnome-session: %s. Updates will not be available.",
                  error->message);
      g_clear_error (&error);
    }

  if (self->updater_proxy != NULL && self->session_proxy != NULL)
    {
      sync_initial_state_from_updater (self);
    }

  self->create_system_details_id = g_idle_add (G_SOURCE_FUNC (cc_about_page_create_system_details), self);
}
