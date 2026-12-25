// Démonstration de l'accueil : tout se passe dans la page. Les phrases sont dans le formulaire.
(function () {
  var form = document.getElementById('demo'), champ = form.querySelector('input');
  var scene = document.getElementById('scene'), dit = document.getElementById('retour'), ticket = document.getElementById('ticket');
  var fini = 0;
  function nouveau() {
    ticket.textContent = String(Math.floor(100000 + Math.random() * 900000)).replace(/(...)/, '$1 ');
  }
  nouveau();
  form.addEventListener('submit', function (e) {
    e.preventDefault();
    if (champ.value.replace(/\D/g, '') !== ticket.textContent.replace(/\D/g, '')) {
      dit.textContent = form.dataset.wrong;
      return;
    }
    champ.value = '';
    scene.classList.add('allumee');
    var fin = Date.now() + 10000;
    dit.textContent = form.dataset.open;
    clearTimeout(fini);
    fini = setTimeout(function () {
      scene.classList.remove('allumee');
      nouveau();
      dit.textContent = form.dataset.over;
    }, fin - Date.now());
  });
})();
