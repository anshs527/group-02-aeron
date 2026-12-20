# Compute Engine UDP experiment

Allow 1–2 engineering days for configuration and review. Use an existing
dedicated project with billing, Compute Engine, OS Login and IAP APIs enabled.
Obtain explicit authorization before any cloud change, including SSH setup,
apply, or destroy. Use local ADC or impersonation. Keep keys outside the checkout.

## Inventory and access

Review an expected 11 additions: two custom VPCs, two regional subnets, one
management router and NAT, three firewall rules, and two instances. Allow quota
for four E2 vCPUs in us-central1, two VMs in us-central1-a, 80 GB standard PD,
one regional NAT IPv4 address and the listed networking objects. Verify regional
and global quota headroom, zone capacity and the pinned public image before apply.
Use a unique experiment name and matching local workspace for every deployment.

Use Compute Viewer for inventory and read-only planning. For deployment scope
Compute Instance Admin v1, Compute Network Admin and Compute Security Admin to
the dedicated project. Preconfigure IAM separately. Guest operators need IAP
Tunnel Resource Accessor restricted to the two instances and destination port 22,
Compute Viewer and OS Admin Login for sudo. Guests use no cloud service account.

Management SSH enters through IAP. Management NAT supports package downloads.
The isolated data subnet uses the Vagrant addresses and streams. Exchange receives
UDP 18001/18003, trader 18002/18004. Both receive reorder probes on 18005 and
Aeron control traffic on Linux ephemeral ports 32768–60999 from the opposite
guest only. Verify the guest range with sysctl net.ipv4.ip_local_port_range.

## Cost review (2026-12-11, USD)

Two on-demand e2-standard-2 guests for four hours at $0.06701142 per VM-hour
cost $0.54. At $0.04/GB-month and 730 hours/month the disks cost $0.02.
Allow $0.012 for two NAT clients at $0.0014/client-hour and $0.02 for one NAT IP.
Allow 10 GiB processed at $0.045/GiB and 1 GiB internet egress at an assumed
$0.12/GiB. Total about $1.16 before taxes, discounts or credits. Same-zone
private UDP stays local. Reprice before use. Proposed approval ceiling $5/run.
Set a teardown reminder inside four hours. Automatic VM deletion bounds compute
time; surviving network resources and traffic can still incur charges.
[Compute](https://cloud.google.com/products/compute/pricing/general-purpose),
[disks](https://cloud.google.com/products/block-storage),
[NAT](https://cloud.google.com/nat/pricing), [traffic](https://cloud.google.com/vpc/network-pricing).

## Review and authorized operation

From this directory use a private local checkout and umask 077. Initialize with
terraform init -backend=false -lockfile=readonly, then run terraform fmt -check
-recursive, terraform validate and terraform test -verbose. The test uses a mock
provider. For authorized project review copy experiment.tfvars.example to
experiment.tfvars, fill in both values, and export HFT_PROJECT and HFT_EXPERIMENT
to those same values. Run:

```sh
terraform workspace new "$HFT_PROJECT-$HFT_EXPERIMENT" # select on subsequent runs
gcloud compute images describe ubuntu-2404-noble-amd64-v20261024 --project=ubuntu-os-cloud
terraform plan -var-file=experiment.tfvars -out=experiment.tfplan
terraform show experiment.tfplan
```

After approval apply that saved plan. Review the working tree and the file
manifest before uploading. From the repository root stage one local snapshot
for both guests (including reviewed untracked source files):

```bash
set -euo pipefail
umask 077
stage=$(mktemp -d)
git ls-files --cached --others --exclude-standard --deduplicate -z |
  while IFS= read -r -d '' path; do
    if [[ -e $path || -L $path ]]; then
      printf '%s\0' "$path"
    fi
  done >"$stage/manifest"
tar --null --no-recursion -T "$stage/manifest" -cf "$stage/src.tar"
git rev-parse HEAD >"$stage/source-revision.txt"
git status --porcelain >>"$stage/source-revision.txt"
sha256sum "$stage/src.tar" >>"$stage/source-revision.txt"
tar -rf "$stage/src.tar" -C "$stage" source-revision.txt
# Log the digest of the completed archive sent to both guests.
sha256sum "$stage/src.tar" | tee "$stage/upload.sha256"
for role in exchange trader; do
  gcloud compute ssh "$HFT_EXPERIMENT-$role" --project="$HFT_PROJECT" --zone=us-central1-a \
    --tunnel-through-iap --command='set -e
      incoming=$(sudo mktemp -d /opt/hft-upload.XXXXXXXX)
      trap "sudo rm -rf -- $incoming" EXIT
      sudo chown "$(id -u):$(id -g)" "$incoming"
      tar -xf - -C "$incoming"
      sudo rm -rf -- /opt/hft
      sudo mv -T -- "$incoming" /opt/hft
      bash /opt/hft/infra/terraform/prepare-guest.sh '"$role" <"$stage/src.tar"
done
for scenario in happy no-peer disconnect-after-command slow-consumer stalled-consumer loss reorder; do
  HFT_GCP=1 bash infra/vagrant/acceptance.sh "$scenario"
done
```

Preserve the host logs, image pin, snapshot metadata and plan inventory.
For teardown including partial apply or VM expiry, return to the original
workspace, check terraform workspace show and run terraform plan -destroy
-var-file=experiment.tfvars -out=destroy.tfplan. Review terraform show
destroy.tfplan and apply the approved destroy plan. Verify terraform state list
is empty and compare project inventory for instances, disks, addresses, routers,
NAT, firewalls, subnets and networks against the pre-run inventory. Investigate
any surviving experiment-prefixed resources before retiring local state.

## Cloud validation checkpoint

Before running any project command, record written approval for the project
ID, allowed resources and zones, spending ceiling, maximum run duration, and
the scope of teardown. The current topology proposes the 11 additions above
in `us-central1` with both guests in `us-central1-a`. The dated cost model above
is for planning. Capture current rates and quota for the authorized project.

After the UDP fixture and fault scenarios pass, configure and build the
Release preset on both guests from the same staged snapshot. Preserve both
build logs and the snapshot digest. Run paired examples from the repository
root, alternating order by seed, with the same staging, firewall, and guest
settings.

```bash
HFT_GCP=1 bash infra/vagrant/acceptance.sh workload 22 yield 64
HFT_GCP=1 bash infra/vagrant/acceptance.sh workload 22 spin 32
HFT_GCP=1 bash infra/vagrant/acceptance.sh workload 23 spin 32
HFT_GCP=1 bash infra/vagrant/acceptance.sh workload 23 yield 64
HFT_GCP=1 bash infra/vagrant/acceptance.sh workload 24 yield 64
HFT_GCP=1 bash infra/vagrant/acceptance.sh workload 24 spin 32
```

The local search retained `yield/64`. Here `spin/32` is the same manual
comparison used in the local experiment. Check each pair's plan digest and
apply the response and service latency gates from the local runner to the
archived metadata. The host launcher records resolved workload metadata,
histograms, exchange/trader/driver logs, VM inventory, and source identity.
Keep each trial's archive before teardown. Report client RTT measured on
the trader's monotonic clock. Guest UTC, NTP status, and chrony tracking
when available provide clock context. If offset uncertainty is unavailable,
record that limitation and leave one-way latency unreported.

Record apply and destroy timestamps, actual resource lifetimes, billing
evidence when available, and the final state and inventory checks. Use the
reviewed destroy plan only for resources created for this run.
