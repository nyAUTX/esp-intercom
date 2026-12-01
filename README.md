# esp-intercom

Departure monitor (Wiener Linien + ÖBB) and Fermax 4+N intercom replacement, built on the Waveshare ESP32-P4-WIFI6-Touch-LCD-5 (5" touch display, 720×1280).

<table>
  <tr>
    <td align="center"><img src="docs/images/home.png" width="260" alt="Home screen: clock, four departure rows (U2, U1, O, S-Bahn), Home Assistant buttons, door opener and doorbell"></td>
    <td align="center"><img src="docs/images/detail-u2-disruption.png" width="260" alt="U2 detail view towards Karlsplatz with the next departures and a yellow disruption banner"></td>
    <td align="center"><img src="docs/images/detail-sbahn.png" width="260" alt="S-Bahn detail view towards Floridsdorf with lines, train types, a cancelled and a delayed train"></td>
  </tr>
  <tr>
    <td align="center"><b>Home screen</b></td>
    <td align="center"><b>U2 with a disruption</b></td>
    <td align="center"><b>S-Bahn</b></td>
  </tr>
</table>

<sub>Screenshots from the PC simulator (`firmware/sim`), with recorded data and the test disruptions switched on.</sub>

## What it does

- **Departure board for Wien Praterstern:** U2, U1 and tram O (Wiener Linien real-time data and timetable), S-Bahn and REX (ÖBB). Green icon = live time; line or dot under the time = step-free or not.
- **Directions:** tap a row to see the opposite direction. Hold a row for the next 15 departures with destination, line, train type, delays and cancellations.
- **Disruptions:** Wiener Linien disruptions put a warning triangle on the line badge. The detail view shows the text in a scrolling banner.
- **Intercom:** opens the building door and mutes or unmutes the Fermax doorbell, wired to the 4+N lines through isolated outputs.
- **Home Assistant:** three configurable buttons (label and Material Design icon set from Home Assistant), plus door, bell, brightness and sensors over MQTT discovery.
- **Updates:** installs new GitHub releases over the air, with automatic rollback.
- **Settings:** hold the clock. Brightness (manual or from a light sensor), train icons, Wi-Fi, Home Assistant, firmware info.

## Repository

- [firmware/](firmware/): ESP-IDF project. Build, flash, releases, configuration, and the [PC simulator](firmware/README.md#simulator-pc), which runs the UI on Windows without the board.
- [docs/PLAN.md](docs/PLAN.md): hardware, intercom interface, data sources, milestones.
- [docs/CLION_SETUP.md](docs/CLION_SETUP.md): step-by-step CLion setup, build and flash.
