// Démonstration de l'accueil : tout se passe dans la page, avec un vrai
// compte à rebours. Les phrases sont dans le HTML de chaque langue.
(function () {
  var liste = document.getElementById('appareils'), mots = liste.dataset;
  var form = document.getElementById('demo'), champ = form.querySelector('input');
  var dit = document.getElementById('retour'), ticket = document.getElementById('ticket');

  function duree(s) {
    var h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, r = s % 60;
    return (h ? h + ':' + (m < 10 ? '0' : '') : '') + m + ':' + (r < 10 ? '0' : '') + r;
  }
  function montrer(li) {
    var reste = Math.round(((li.fin || 0) - Date.now()) / 1000), ouvert = reste > 0;
    li.classList.toggle('ouvert', ouvert);
    li.querySelector('.etat').textContent = ouvert ? mots.left + ' ' + duree(reste) : mots.cut;
    li.querySelectorAll('[data-min]').forEach(function (b) { b.hidden = ouvert; });
    li.querySelector('.fermer').hidden = !ouvert;
    if (!ouvert) li.fin = 0;
  }
  function ouvrir(li, minutes) {
    li.fin = Date.now() + minutes * 60000;
    montrer(li);
  }
  function nouveau() {
    ticket.textContent = String(Math.floor(100000 + Math.random() * 900000)).replace(/(...)/, '$1 ');
  }

  liste.addEventListener('click', function (e) {
    var b = e.target.closest('button');
    if (!b) return;
    var li = b.closest('li');
    if (b.className === 'confiance') {
      li.classList.add('ouvert');
      li.querySelector('.etat').textContent = mots.always;
      li.tabIndex = -1;
      li.focus();
      b.remove();
      return;
    }
    if (b.dataset.min) ouvrir(li, +b.dataset.min);
    else { li.fin = 0; montrer(li); }
    li.querySelector('button:not([hidden])').focus();  // le bouton touché vient de disparaître
  });
  setInterval(function () {
    liste.querySelectorAll('li').forEach(function (li) { if (li.fin) montrer(li); });
  }, 500);

  // L'animation ne tourne que lorsqu'on la voit, jamais si le visiteur a
  // demandé moins de mouvement, et plus du tout s'il l'a arrêtée lui-même.
  var film = document.getElementById('film'), auto = false;
  if ('IntersectionObserver' in window && !matchMedia('(prefers-reduced-motion:reduce)').matches) {
    film.addEventListener('pause', function () { if (!auto) vue.disconnect(); });
    var vue = new IntersectionObserver(function (e) {
      if (e[e.length - 1].isIntersecting) { auto = false; film.play().catch(function () {}); }
      else if (!film.paused) { auto = true; film.pause(); }
    }, { threshold: 0.4 });
    vue.observe(film);
  }

  nouveau();
  form.addEventListener('submit', function (e) {
    e.preventDefault();
    if (champ.value.replace(/\D/g, '') !== ticket.textContent.replace(/\D/g, '')) {
      dit.textContent = form.dataset.wrong;
      return;
    }
    champ.value = '';
    ouvrir(document.getElementById('tablette'), 15);
    dit.textContent = form.dataset.ok;
    nouveau();
  });
})();
