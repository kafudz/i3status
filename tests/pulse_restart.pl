#!/usr/bin/env perl
# Removes sinks from and restarts a private PulseAudio server under a running
# i3status. Skipped (exit
# 77) if no server can be started or i3status is built without PulseAudio.
use strict;
use warnings;
use File::Temp qw(tempdir);
use IO::Select;

my $i3status = shift or die "usage: $0 <i3status>\n";
my $dir = tempdir(CLEANUP => 1);
$ENV{HOME} = $ENV{XDG_RUNTIME_DIR} = $dir;
delete @ENV{qw(PULSE_SERVER DBUS_SESSION_BUS_ADDRESS)};

my $running = 0;
sub stop_server {
    system('pulseaudio --kill >/dev/null 2>&1') if $running;
    $running = 0;
}
END { local $?; stop_server() if defined $dir; }

sub start_server {
    my ($volume) = @_;
    return 0 if system("pulseaudio -n --daemonize=yes --exit-idle-time=-1 "
                       . "--load='module-null-sink sink_name=t' "
                       . "--load=module-native-protocol-unix >/dev/null 2>&1") != 0;
    $running = 1;
    sleep 1;
    system('pactl set-default-sink t') == 0 or return 0;
    return system("pactl set-sink-volume t $volume%") == 0;
}

exit 77 unless `ldd '$i3status'` =~ /libpulse/ && start_server(30);

open(my $conf, '>', "$dir/conf") or die;
print $conf <<'CONF';
general {
    output_format = "none"
    interval = 1
}
order += "volume m"
order += "volume usb"
volume m {
    format = "%volume"
    device = "pulse"
}
volume usb {
    format = "%volume"
    device = "pulse:usb"
}
CONF
close($conf);

my $pid = open(my $out, '-|', $i3status, '-c', "$dir/conf") or die "start: $!";
my $select = IO::Select->new($out);
my $buffer = '';

# Reads output until the wanted line shows up or the time is over.
sub wait_for {
    my ($wanted, $step) = @_;
    my $end = time() + 8;
    my $last = '';
    while (time() < $end) {
        next unless $select->can_read(1);
        sysread($out, $buffer, 4096, length($buffer)) or last;
        while ($buffer =~ s/^(.*)\n//) {
            $last = $1;
            return 1 if $last eq $wanted;
        }
    }
    print "$step: expected '$wanted', last output '$last'\n";
    return 0;
}

sub add_sink {
    my ($volume) = @_;
    my $module = `pactl load-module module-null-sink sink_name=usb`;
    chomp($module);
    system("pactl set-sink-volume usb $volume%");
    return $module;
}

# A sink which is not there is shown as 0%.
my $ok = wait_for('30% | 0%', 'initial volume');
for my $volume (40, 85) {
    last unless $ok;
    my $module = add_sink($volume);
    $ok = wait_for("30% | $volume%", "sink added at $volume%");
    system("pactl unload-module $module");
    $ok &&= wait_for('30% | 0%', 'sink removed');
}
for my $volume (70, 40, 90) {
    last unless $ok;
    stop_server();
    sleep 2;
    $ok = start_server($volume) && wait_for("$volume% | 0%", "restart to $volume%");
}
kill('TERM', $pid);
close($out);
exit($ok ? 0 : 1);
