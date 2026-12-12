terraform {
  required_version = "= 1.12.2"
  required_providers {
    google = {
      source  = "hashicorp/google"
      version = "= 6.45.0"
    }
  }
}
variable "project" {
  type = string
}
variable "experiment" {
  type = string
  validation {
    condition     = can(regex("^[a-z][a-z0-9-]{0,24}[a-z0-9]$", var.experiment))
    error_message = "Use a unique lowercase experiment name of 2–26 characters."
  }
}
locals {
  zone   = "us-central1-a"
  region = "us-central1"
  peers  = { exchange = "192.168.249.11", trader = "192.168.249.12" }
  image  = "projects/ubuntu-os-cloud/global/images/ubuntu-2404-noble-amd64-v20261024"
}
provider "google" {
  project = var.project
  region  = local.region
  zone    = local.zone
}
resource "google_compute_network" "lan" {
  for_each                        = toset(["management", "data"])
  name                            = "${var.experiment}-${each.key}"
  auto_create_subnetworks         = false
  delete_default_routes_on_create = each.key == "data"
}
resource "google_compute_subnetwork" "lan" {
  for_each      = google_compute_network.lan
  name          = each.value.name
  network       = each.value.id
  ip_cidr_range = each.key == "data" ? "192.168.249.0/24" : "10.93.0.0/24"
}
resource "google_compute_router" "management" {
  name    = "${var.experiment}-router"
  network = google_compute_network.lan["management"].id
}
resource "google_compute_router_nat" "packages" {
  name                               = "${var.experiment}-nat"
  router                             = google_compute_router.management.name
  nat_ip_allocate_option             = "AUTO_ONLY"
  source_subnetwork_ip_ranges_to_nat = "LIST_OF_SUBNETWORKS"
  subnetwork {
    name                    = google_compute_subnetwork.lan["management"].id
    source_ip_ranges_to_nat = ["PRIMARY_IP_RANGE"]
  }
}
resource "google_compute_firewall" "iap" {
  name          = "${var.experiment}-iap"
  network       = google_compute_network.lan["management"].id
  source_ranges = ["35.235.240.0/20"]
  target_tags   = ["${var.experiment}-guest"]
  allow {
    protocol = "tcp"
    ports    = ["22"]
  }
}
resource "google_compute_firewall" "udp" {
  for_each      = local.peers
  name          = "${var.experiment}-${each.key}-udp"
  network       = google_compute_network.lan["data"].id
  source_ranges = [format("%s/32", local.peers[each.key == "exchange" ? "trader" : "exchange"])]
  target_tags   = ["${var.experiment}-${each.key}"]
  allow {
    protocol = "udp"
    ports    = concat(each.key == "exchange" ? ["18001", "18003"] : ["18002", "18004"], ["18005", "32768-60999"])
  }
}
resource "google_compute_instance" "guest" {
  for_each     = local.peers
  name         = "${var.experiment}-${each.key}"
  machine_type = "e2-standard-2"
  zone         = local.zone
  tags         = ["${var.experiment}-guest", "${var.experiment}-${each.key}"]
  labels       = { experiment = var.experiment, role = each.key }
  metadata     = { enable-oslogin = "TRUE", block-project-ssh-keys = "TRUE" }
  boot_disk {
    auto_delete = true
    initialize_params {
      image = local.image
      type  = "pd-standard"
      size  = 40
    }
  }
  network_interface {
    subnetwork = google_compute_subnetwork.lan["management"].id
  }
  network_interface {
    subnetwork = google_compute_subnetwork.lan["data"].id
    network_ip = each.value
  }
  scheduling {
    automatic_restart           = false
    instance_termination_action = "DELETE"
    max_run_duration {
      seconds = 14400
    }
  }
}
output "guests" {
  value = { for role, guest in google_compute_instance.guest : role => { name = guest.name, zone = guest.zone, address = local.peers[role] } }
}
