mock_provider "google" {}
variables {
  project    = "offline-review"
  experiment = "udp-review"
}
run "two_private_guests" {
  command = plan
  assert {
    condition = length(google_compute_instance.guest) == 2 && alltrue([
      for guest in google_compute_instance.guest : length(guest.network_interface) == 2 &&
      alltrue([for nic in guest.network_interface : length(nic.access_config) == 0]) &&
      guest.boot_disk[0].auto_delete && guest.boot_disk[0].initialize_params[0].image == local.image &&
      guest.scheduling[0].max_run_duration[0].seconds == 14400
    ])
    error_message = "Expected two private dual-NIC guests with pinned images and four-hour lifetimes."
  }
}
