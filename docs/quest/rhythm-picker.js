function openQuestRhythmPicker(trigger, {cells, selected, onSelect, autoKit = false}) {
  const dialog = document.createElement("dialog");
  dialog.className = "quest-rhythm-picker";
  dialog.setAttribute("aria-label", "Choose a rhythm");
  dialog.innerHTML = '<div class="quest-rhythm-head"><strong>CHOOSE A RHYTHM</strong><button type="button">BACK</button></div>' +
    '<div class="quest-rhythm-grid"></div>';
  const head = dialog.querySelector(".quest-rhythm-head");
  const grid = dialog.querySelector(".quest-rhythm-grid");
  let selectedButton;

  function choice({name, steps, hits}, value) {
    const button = document.createElement("button");
    button.type = "button";
    button.textContent = name;
    button.setAttribute("aria-pressed", String(value === selected));
    if (steps) {
      const strip = document.createElement("span");
      strip.className = "quest-rhythm-pulses";
      strip.setAttribute("aria-hidden", "true");
      let count = 0;
      for (let pulse = 0; pulse < steps; pulse++) {
        const mark = document.createElement("i");
        if ((hits >>> pulse) & 1) {
          mark.className = "hit";
          count++;
        }
        strip.append(mark);
      }
      button.append(strip);
      button.setAttribute("aria-label", `${name}, ${count} hits in ${steps} pulses`);
    }
    if (value === selected) selectedButton = button;
    button.addEventListener("click", () => {
      dialog.close();
      onSelect(value);
    });
    return button;
  }

  const back = head.querySelector("button");
  back.addEventListener("click", () => dialog.close());
  if (autoKit) head.insertBefore(choice({name: "AUTO KIT"}, 0), back);
  grid.append(choice({name: "EUCLID"}, autoKit ? cells.length + 1 : 0));
  cells.forEach((cell, index) => grid.append(choice(cell, index + 1)));
  grid.append(choice({name: "RANDOM"}, cells.length + (autoKit ? 2 : 1)));
  dialog.addEventListener("close", () => {
    dialog.remove();
    if (trigger.isConnected) trigger.focus({preventScroll: true});
  }, {once: true});
  document.body.append(dialog);
  dialog.showModal();
  (selectedButton || back).focus();
}
