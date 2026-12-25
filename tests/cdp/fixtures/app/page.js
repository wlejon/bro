let clicks = 0;
window.trusted = null;
document.getElementById('add').addEventListener('click', (e) => {
    window.trusted = e.isTrusted;
    clicks++;
    document.getElementById('count').textContent = String(clicks);
    const li = document.createElement('li');
    li.className = 'added';
    li.textContent = 'item ' + clicks;
    document.getElementById('list').appendChild(li);
});
window.early = window.fromClient;
console.log('page is up', { answer: 42 });
