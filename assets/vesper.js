document.querySelectorAll('[data-until]').forEach(function(el){
  var end = parseInt(el.dataset.until, 10);
  function tick(){
    var s = Math.round((end - Date.now()) / 1000);
    if (s <= 0) { el.textContent = '0:00'; setTimeout(function(){ location.reload(); }, 3000); return; }
    var h = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60), r = s % 60;
    el.textContent = (h ? h + ':' + String(m).padStart(2, '0') : m) + ':' + String(r).padStart(2, '0');
    setTimeout(tick, 1000);
  }
  tick();
});
// La box met parfois plusieurs secondes à répondre : le bouton touché tourne
// jusqu'à la page suivante, et un second appui est ignoré (deux appuis sur
// « +15 min » donneraient 30 min).
(function(){
  var busy = null;
  document.addEventListener('submit', function(e){
    if (busy) { e.preventDefault(); return; }
    if (e.defaultPrevented) return;
    busy = e.submitter || e.target.querySelector('button');
    if (!busy) { busy = {classList: {remove: function(){}}, removeAttribute: function(){}}; return; }
    busy.classList.add('busy'); busy.setAttribute('aria-busy', 'true');
  });
  window.addEventListener('pageshow', function(e){  // retour arrière : page gardée en mémoire
    if (e.persisted && busy) { busy.classList.remove('busy'); busy.removeAttribute('aria-busy'); busy = null; }
  });
})();
