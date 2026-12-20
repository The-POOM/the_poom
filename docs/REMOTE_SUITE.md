# Remote Suite

Open **THE ZEN → REMOTE SUITE** to use a custom button layout with a remote from your SD card.

## Create a layout

1. Save a profile in **IR DISCOVERY**, or put a Flipper `.ir` file in `/ir/remotes/` on the SD card.
2. Open **REMOTE SUITE → CREATE REMOTE** and choose the Flipper file. Use **Left/Right** to scroll long names in a list.
3. Use **Up/Down** to choose a slot and **A** to assign a command. There are eleven slots: the four D-pad directions, standalone **A** and **B**, the four **A + direction** combinations, and **A + B**. The editor shows the POOM control above its assigned remote command. Select **Unassigned** to clear a slot.
4. Hold **A** for one second from any slot, or select **SAVE LAYOUT**, then give it a name. Each layout is saved under `/ir/suite/`. It contains a copy of the assigned commands, including RAW captures, so you can make multiple layouts from one source and use them independently.

## Use a layout

Choose **OPEN REMOTE** and select a saved layout. Press a direction to send its assigned signal. Hold **A** and press a direction to send a command from the second layer. The playback screen shows the regular buttons and last command sent. Holding **A** switches the screen to the **[FN]** shortcuts. Tap **A** or **B** to send its standalone assignment. Hold **A** and press **B** to use the **A + B** assignment. After either type of shortcut, releasing the buttons sends no additional command. Hold **B** for one second to return to Remote Suite. If B is unassigned, a tap also goes back.

## Organise saved remotes

**OPEN REMOTE** lists saved remotes in your own order, with folders and favourites. Folders show as `[Name]` and favourites are marked with `*`; **\* Favourites** at the top lists them together. **A** opens a remote or folder and **B** goes back.

- Press **Right** to move the selected remote or folder, the same way as reordering the main menu: a `>` marks it, **Up/Down** moves it, **A** saves the new order and **B** cancels.
- While a remote is picked up, press **Right** again to put it in a folder. The list offers **Top level**, every folder and **New folder**, so a remote can move into or back out of any folder.
- Press **Left** on an entry for more: **Add to favourites** or **Remove favourite**, **Move to...** and **New folder**. A folder offers **Rename folder**, **Delete folder** and **New folder**. Deleting a folder moves its remotes to the top level.

The organisation is display only. It is kept in `/ir/suite/order.txt`; the remote files are never renamed or moved. If that file is missing or damaged, the remotes return to alphabetical order. **EDIT REMOTE** and **DELETE REMOTE** browse the same folders.

## Aircon remotes

Aircon remotes saved by [IR DISCOVERY](IR_DISCOVERY.md#find-an-aircon) appear with the other remotes and open their own screen: **Left/Right** picks mode, temperature, fan or airflow, **Up/Down** changes it, **A** sends, a tap of **B** turns the aircon off, and holding **B** exits. They have no slots, so **EDIT REMOTE** does not apply to them.

## Edit or delete a layout

- **EDIT REMOTE** opens the current assignments. The assignment list includes the original Flipper file’s commands and the copies already in the layout. Choose **Unassigned** to clear a slot. Hold **A** for one second or select **SAVE LAYOUT** to update the selected layout under the same name. Older layouts ask you to select their original file once. Saving remembers that link. If the original is unavailable, press **B** at the source picker to edit using the saved commands.
- **DELETE REMOTE** shows the selected layout and defaults to **Keep remote**. Select **Delete layout** to remove its copy under `/ir/suite/`. The source Flipper file remains available under `/ir/remotes/`.

## Hardware checks

- Import a saved IR Discovery profile that includes both parsed and RAW commands.
- Assign commands to a plain direction and the same direction with the A modifier. Save the layout, reboot and verify both commands on the TV.
- Check that standalone A and B send their assignments, releasing A after a shortcut sends no extra command, A + B sends only its own assignment, and holding B on its own returns to Remote Suite without sending its assignment.
- Create two folders, move a remote into one and back to the top level, reorder entries in each view, add and remove favourites, reboot and check that the order is kept. Delete `/ir/suite/order.txt` and check that every remote is still listed alphabetically.
- Open a saved aircon remote, change each setting including every fan speed and airflow option, send with A, turn off with a tap of B and exit with a hold of B.
- Exit Remote Suite with B and verify that POOM returns to **THE ZEN**. Open the original profile through **IR UNIV → FLIPPER FILE** and verify its commands.
